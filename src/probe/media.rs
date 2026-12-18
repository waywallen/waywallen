use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::process::Stdio;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;

use super::program::Program;
use anyhow::{anyhow, bail, Context, Result};
use serde::Deserialize;
use std::collections::HashMap;
use std::sync::RwLock;
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::process::{Child, ChildStdin, ChildStdout, Command};
use tokio::sync::Mutex;
use tokio::task::JoinSet;

use super::stat::{self, Dependency};
use crate::process_stdio::ChildStderrCapture;

// The worker accepts a 2 MiB configure line and caps Lua dependency paths
// at 512 KiB before JSON escaping. Only timelines can have 8192 snapshots.
pub(super) const MAX_CONFIGURE_LINE: usize = 2 * 1024 * 1024;
pub(super) const MAX_CONTROL_LINE: usize = 64 * 1024;
pub(super) const MAX_RESPONSE_LINE: usize = 4 * 1024 * 1024;
const MAX_TIMELINE_LINE: usize = 64 * 1024 * 1024;
const MAX_DEPENDENCIES: usize = 8192;
const START_TIMEOUT: Duration = Duration::from_secs(3);
const ITEM_TIMEOUT: Duration = Duration::from_secs(15);

#[derive(Debug, thiserror::Error)]
#[error("probe protocol error: {0}")]
struct ProtocolError(String);

fn protocol(message: impl Into<String>) -> anyhow::Error {
    ProtocolError(message.into()).into()
}

#[derive(Debug, Clone)]
pub struct ProbeJob {
    pub id: i64,
    pub path: String,
    pub kind: String,
    pub source: String,
    pub wp_type: String,
    pub sub_type: String,
}

#[derive(Debug, Clone, Deserialize)]
pub struct ProbeResult {
    pub request_id: String,
    pub status: String,
    #[serde(default)]
    pub selected_path: Option<String>,
    #[serde(default)]
    pub dependencies: Vec<Dependency>,
    #[serde(default)]
    pub width: Option<i32>,
    #[serde(default)]
    pub height: Option<i32>,
    #[serde(default)]
    pub size: Option<i64>,
    #[serde(default)]
    pub error: Option<String>,
}

#[derive(Default)]
pub struct ProbeBatch {
    pub errors: Vec<String>,
}

pub struct PreparedPrograms {
    programs: HashMap<String, (Arc<Program>, String)>,
}

impl PreparedPrograms {
    pub fn input_kind(&self, source: &str, ty: &str, sub_type: &str) -> Option<String> {
        if let Some((program, revision)) = self
            .programs
            .get(source)
            .filter(|(program, _)| program.types.iter().any(|t| t == ty))
        {
            return Some(format!("lua:{}:{revision}:{ty}:{sub_type}", program.key));
        }
        matches!(ty, "image" | "video").then(|| {
            if sub_type == "timeline" {
                "timeline".into()
            } else {
                "media".into()
            }
        })
    }

    fn configurations(&self) -> Vec<Arc<Program>> {
        let mut programs: Vec<_> = self
            .programs
            .values()
            .map(|(program, _)| Arc::clone(program))
            .collect();
        programs.sort_by(|a, b| a.key.cmp(&b.key));
        programs.dedup_by(|a, b| a.key == b.key);
        programs
    }
}

pub struct ProbeService {
    programs: RwLock<HashMap<String, Arc<Program>>>,
    tool: Option<PathBuf>,
    automatic: bool,
    missing: AtomicBool,
    lock: Mutex<()>,
    item_timeout: Duration,
}

impl Default for ProbeService {
    fn default() -> Self {
        Self::new()
    }
}

impl ProbeService {
    pub fn new() -> Self {
        Self {
            programs: RwLock::new(HashMap::new()),
            tool: None,
            automatic: true,
            missing: AtomicBool::new(false),
            lock: Mutex::new(()),
            item_timeout: ITEM_TIMEOUT,
        }
    }

    pub fn with_tool(tool: Option<PathBuf>) -> Self {
        Self {
            programs: RwLock::new(HashMap::new()),
            tool,
            automatic: false,
            missing: AtomicBool::new(false),
            lock: Mutex::new(()),
            item_timeout: ITEM_TIMEOUT,
        }
    }

    pub fn available(&self) -> bool {
        self.tool_path().is_some()
    }

    pub fn replace_programs(&self, programs: HashMap<String, Arc<Program>>) {
        *self.programs.write().expect("probe programs poisoned") = programs;
    }

    pub async fn prepare_programs(&self) -> Result<PreparedPrograms> {
        let programs = self
            .programs
            .read()
            .expect("probe programs poisoned")
            .clone();
        tokio::task::spawn_blocking(move || {
            let mut revisions = HashMap::new();
            let mut prepared = HashMap::new();
            for (source, program) in programs {
                let revision = revisions
                    .entry(program.key.clone())
                    .or_insert_with(|| program.cache_key())
                    .clone();
                prepared.insert(source, (program, revision));
            }
            PreparedPrograms { programs: prepared }
        })
        .await
        .context("prepare probe programs")
    }

    pub fn program_is_current(&self, prepared: &PreparedPrograms, source: &str) -> bool {
        let programs = self.programs.read().expect("probe programs poisoned");
        match (prepared.programs.get(source), programs.get(source)) {
            (Some((before, _)), Some(now)) => Arc::ptr_eq(before, now),
            (None, None) => true,
            _ => false,
        }
    }

    pub(crate) fn selected_tool(&self) -> Option<PathBuf> {
        if self.automatic {
            locate_tool()
        } else {
            self.tool.clone()
        }
    }

    fn tool_path(&self) -> Option<PathBuf> {
        self.selected_tool().filter(|path| executable(path))
    }

    #[cfg(test)]
    pub(super) fn with_timeout(tool: PathBuf, timeout: Duration) -> Self {
        let mut service = Self::with_tool(Some(tool));
        service.item_timeout = timeout;
        service
    }

    pub async fn execute(
        &self,
        prepared: &PreparedPrograms,
        jobs: Vec<ProbeJob>,
        results: tokio::sync::mpsc::Sender<(ProbeJob, ProbeResult)>,
    ) -> Result<Option<ProbeBatch>> {
        if jobs.is_empty() {
            return Ok(Some(ProbeBatch::default()));
        }
        let _lock = self.lock.lock().await;
        let tool = self.tool_path();
        let Some(tool) = tool else {
            if !self.missing.swap(true, Ordering::Relaxed) {
                log::warn!("waywallen-probe not found; skipping media probe");
            }
            return Ok(None);
        };
        self.missing.store(false, Ordering::Relaxed);
        let programs = prepared.configurations();
        let count = std::thread::available_parallelism()
            .map_or(1, usize::from)
            .min(4)
            .min(jobs.len());
        let jobs = Arc::new(Mutex::new(VecDeque::from(jobs)));
        let mut workers = JoinSet::new();
        for index in 0..count {
            let results = results.clone();
            let item_timeout = self.item_timeout;
            let jobs = jobs.clone();
            let tool = tool.clone();
            let programs = programs.clone();
            workers.spawn(async move {
                let mut batch = ProbeBatch::default();
                let mut worker = None;
                let mut restarts = 0;
                loop {
                    let Some(job) = jobs.lock().await.pop_front() else {
                        break;
                    };
                    if worker.is_none() {
                        match Worker::start(&tool, index, &programs).await {
                            Ok(value) => worker = Some(value),
                            Err(error) => {
                                batch
                                    .errors
                                    .push(format!("probe worker startup: {error:#}"));
                                break;
                            }
                        }
                    }
                    let current = worker.as_mut().unwrap();
                    let mut dependencies = vec![stat::snapshot(&job.path)];
                    let result = tokio::time::timeout(
                        item_timeout,
                        current.request(&job, &mut dependencies),
                    )
                    .await;
                    let value = match result {
                        Ok(Ok(value)) => value,
                        outcome => {
                            if let Ok(Err(error)) = &outcome {
                                if error.is::<ProtocolError>() {
                                    batch.errors.push(format!("{}: {error:#}", job.path));
                                    current.stop().await;
                                    worker = None;
                                    break;
                                }
                            }
                            let error = match outcome {
                                Ok(Err(e)) => format!("{e:#}"),
                                _ => "probe timed out".into(),
                            };
                            log::error!("probe {}: {error}", job.path);
                            let value = ProbeResult {
                                request_id: job.id.to_string(),
                                status: "failed".into(),
                                selected_path: None,
                                dependencies,
                                width: None,
                                height: None,
                                size: None,
                                error: Some(error),
                            };
                            current.stop().await;
                            worker = None;
                            restarts += 1;
                            value
                        }
                    };
                    if results.send((job, value)).await.is_err() {
                        break;
                    }
                    if restarts >= 3 {
                        batch
                            .errors
                            .push("probe worker restart budget exhausted".into());
                        break;
                    }
                }
                if let Some(mut worker) = worker {
                    if let Err(error) = worker.finish().await {
                        batch.errors.push(format!("probe worker finish: {error:#}"));
                    }
                    worker.stop().await;
                }
                batch
            });
        }
        drop(results);
        let mut batch = ProbeBatch::default();
        while let Some(result) = workers.join_next().await {
            let result = result.context("join probe worker")?;
            batch.errors.extend(result.errors);
        }
        Ok(Some(batch))
    }
}

fn executable(path: &Path) -> bool {
    use std::os::unix::fs::PermissionsExt;
    path.metadata()
        .is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
}

fn locate_tool() -> Option<PathBuf> {
    if let Some(path) = std::env::var_os("WAYWALLEN_PROBE_BIN") {
        return Some(PathBuf::from(path));
    }
    if let Ok(path) = std::env::current_exe() {
        let sibling = path.parent()?.join("waywallen-probe");
        if executable(&sibling) {
            return Some(sibling);
        }
    }
    std::env::split_paths(&std::env::var_os("PATH").unwrap_or_default())
        .map(|p| p.join("waywallen-probe"))
        .find(|p| executable(p))
}

#[derive(serde::Serialize)]
struct Configure<'a> {
    event: &'static str,
    programs: &'a [&'a Program],
    #[serde(rename = "final", skip_serializing_if = "Option::is_none")]
    last: Option<bool>,
}

#[derive(Deserialize)]
struct Response {
    event: String,
    request_id: String,
    #[serde(deserialize_with = "read_dependencies")]
    dependencies: Vec<Dependency>,
    selected_path: Option<String>,
    status: Option<String>,
    width: Option<i32>,
    height: Option<i32>,
    size: Option<i64>,
    error: Option<String>,
}

fn read_dependencies<'de, D: serde::Deserializer<'de>>(
    deserializer: D,
) -> Result<Vec<Dependency>, D::Error> {
    struct Dependencies;
    impl<'de> serde::de::Visitor<'de> for Dependencies {
        type Value = Vec<Dependency>;

        fn expecting(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
            write!(f, "at most {MAX_DEPENDENCIES} probe dependencies")
        }

        fn visit_seq<A: serde::de::SeqAccess<'de>>(
            self,
            mut seq: A,
        ) -> Result<Self::Value, A::Error> {
            let mut values = Vec::new();
            while let Some(value) = seq.next_element()? {
                if values.len() == MAX_DEPENDENCIES {
                    return Err(serde::de::Error::custom("too many probe dependencies"));
                }
                values.push(value);
            }
            Ok(values)
        }
    }
    deserializer.deserialize_seq(Dependencies)
}

struct Worker {
    child: Child,
    input: Option<ChildStdin>,
    output: BufReader<ChildStdout>,
    stderr: ChildStderrCapture,
}

impl Worker {
    async fn start(path: &Path, index: usize, programs: &[Arc<Program>]) -> Result<Self> {
        let mut command = Command::new(path);
        command
            .kill_on_drop(true)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        unsafe {
            command.pre_exec(|| {
                let memory = libc::rlimit {
                    rlim_cur: 2 * 1024 * 1024 * 1024,
                    rlim_max: 2 * 1024 * 1024 * 1024,
                };
                if libc::setrlimit(libc::RLIMIT_AS, &memory) != 0 {
                    return Err(std::io::Error::last_os_error());
                }
                Ok(())
            });
        }
        let mut child = command.spawn()?;
        let stderr = ChildStderrCapture::spawn(
            child.stderr.take().unwrap(),
            format!("waywallen::probe::worker{index}"),
        );
        let mut worker = Self {
            input: child.stdin.take(),
            output: BufReader::new(child.stdout.take().unwrap()),
            child,
            stderr,
        };
        let ready = match tokio::time::timeout(
            START_TIMEOUT,
            worker.message::<serde_json::Value>(MAX_CONTROL_LINE),
        )
        .await
        {
            Ok(Ok(ready)) => ready,
            outcome => {
                worker.stop().await;
                bail!("probe handshake failed: {outcome:?}");
            }
        };
        if ready["event"] != "ready" || ready["protocol_version"] != 2 {
            worker.stop().await;
            bail!("unsupported probe handshake: {ready}");
        }
        let chunked = ready["configure_chunks"] == true;
        let configure = async {
            let programs: Vec<_> = programs.iter().map(Arc::as_ref).collect();
            if chunked && !programs.is_empty() {
                for (i, program) in programs.iter().enumerate() {
                    worker
                        .configure(std::slice::from_ref(program), Some(i + 1 == programs.len()))
                        .await?;
                }
            } else {
                worker.configure(&programs, chunked.then_some(true)).await?;
            }
            worker.message::<serde_json::Value>(MAX_CONTROL_LINE).await
        };
        match tokio::time::timeout(START_TIMEOUT, configure).await {
            Ok(Ok(message)) if message["event"] == "configured" => {}
            Ok(Ok(message)) => {
                worker.stop().await;
                bail!("probe configuration failed: unexpected message {message}");
            }
            Ok(Err(error)) => {
                worker.stop().await;
                bail!("probe configuration failed: {error:#}");
            }
            Err(error) => {
                worker.stop().await;
                bail!("probe configuration failed: {error}");
            }
        }
        Ok(worker)
    }

    async fn configure(&mut self, programs: &[&Program], last: Option<bool>) -> Result<()> {
        let mut message = serde_json::to_vec(&Configure {
            event: "configure",
            programs,
            last,
        })?;
        message.push(b'\n');
        if message.len() > MAX_CONFIGURE_LINE {
            let reason = if last.is_none() {
                "; probe worker does not support chunked configuration"
            } else {
                ""
            };
            return Err(protocol(format!(
                "probe configuration is {} bytes, exceeding the {MAX_CONFIGURE_LINE} byte limit{reason}",
                message.len()
            )));
        }
        self.input
            .as_mut()
            .ok_or_else(|| anyhow!("probe stdin closed"))?
            .write_all(&message)
            .await?;
        Ok(())
    }

    async fn message<T: serde::de::DeserializeOwned>(&mut self, limit: usize) -> Result<T> {
        let mut bytes = Vec::new();
        loop {
            let buffer = self.output.fill_buf().await?;
            if buffer.is_empty() {
                bail!("probe stdout closed");
            }
            let end = buffer.iter().position(|b| *b == b'\n').map(|i| i + 1);
            let count = end.unwrap_or(buffer.len());
            if bytes.len() + count > limit {
                return Err(protocol(format!(
                    "probe response exceeds the {} byte limit ({} bytes read)",
                    limit,
                    bytes.len() + count
                )));
            }
            bytes.extend_from_slice(&buffer[..count]);
            self.output.consume(count);
            if end.is_some() {
                return serde_json::from_slice(&bytes).map_err(|e| protocol(e.to_string()));
            }
        }
    }

    async fn request(
        &mut self,
        job: &ProbeJob,
        dependencies: &mut Vec<Dependency>,
    ) -> Result<ProbeResult> {
        self.stderr
            .set_context(format!("request={} path={:?}", job.id, job.path));
        let request_id = job.id.to_string();
        let mut request = serde_json::to_vec(
            &serde_json::json!({"request_id":request_id, "path":job.path, "kind":job.kind, "source":job.source, "wp_type":job.wp_type, "sub_type":job.sub_type, "selection_version":1}),
        )?;
        request.push(b'\n');
        self.input
            .as_mut()
            .ok_or_else(|| anyhow!("probe stdin closed"))?
            .write_all(&request)
            .await?;
        let limit = if job.kind == "timeline" {
            MAX_TIMELINE_LINE
        } else {
            MAX_RESPONSE_LINE
        };
        let mut resolved = false;
        let value = loop {
            let response: Response = self.message(limit).await?;
            if response.request_id != request_id {
                return Err(protocol("mismatched request id"));
            }
            validate_dependencies(&response.dependencies, &job.path)?;
            match response.event.as_str() {
                "resolved" => {
                    *dependencies = response.dependencies;
                    resolved = true;
                }
                "result" if resolved => {
                    break ProbeResult {
                        request_id: response.request_id,
                        status: response.status.ok_or_else(|| protocol("missing status"))?,
                        selected_path: response.selected_path,
                        dependencies: response.dependencies,
                        width: response.width,
                        height: response.height,
                        size: response.size,
                        error: response.error,
                    }
                }
                _ => return Err(protocol("unexpected probe response")),
            }
        };
        if value
            .selected_path
            .as_deref()
            .is_some_and(|path| !local_path(path))
        {
            return Err(protocol("invalid selected path"));
        }
        if !matches!(
            value.status.as_str(),
            "ok" | "failed" | "unsupported" | "input_changed"
        ) || value.size.is_some_and(|n| n < 0)
            || value.width.is_some_and(|n| n <= 0)
            || value.height.is_some_and(|n| n <= 0)
            || value.width.is_some() != value.height.is_some()
            || (value.status == "ok" && value.width.is_none() && value.size.is_none())
        {
            return Err(protocol("invalid metadata"));
        }
        Ok(value)
    }

    async fn stop(&mut self) {
        self.input.take();
        if tokio::time::timeout(Duration::from_millis(500), self.child.wait())
            .await
            .is_err()
        {
            let _ = self.child.start_kill();
            let _ = tokio::time::timeout(Duration::from_millis(500), self.child.wait()).await;
        }
        let _ = self.stderr.drain(Duration::from_millis(250)).await;
    }

    async fn finish(&mut self) -> Result<()> {
        self.input.take();
        let remaining = tokio::time::timeout(Duration::from_millis(500), self.output.fill_buf())
            .await
            .context("probe stdout did not close")??;
        if !remaining.is_empty() {
            return Err(protocol("unexpected trailing output"));
        }
        let status = tokio::time::timeout(Duration::from_millis(500), self.child.wait())
            .await
            .context("probe worker did not exit")??;
        if !status.success() {
            bail!("probe worker exited {status}");
        }
        Ok(())
    }
}

fn validate_dependencies(values: &[Dependency], root: &str) -> Result<()> {
    if values.is_empty()
        || !values.iter().any(|d| d.path == root)
        || values.iter().any(|d| {
            !local_path(&d.path)
                || d.size.is_some_and(|n| n < 0)
                || !matches!(d.kind.as_str(), "file" | "directory" | "missing")
        })
    {
        return Err(protocol("invalid dependencies"));
    }
    Ok(())
}

fn local_path(path: &str) -> bool {
    Path::new(path).is_absolute() && path.len() <= 16384 && !path.contains('\0')
}
