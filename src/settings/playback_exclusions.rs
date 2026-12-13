use std::sync::Arc;

use serde::{Deserialize, Serialize, Serializer};
use wildmatch::WildMatch;

pub const MAX_PLAYBACK_EXCLUSION_BYTES: usize = 256;
const MAX_RULES_PER_FIELD: usize = 64;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum PlaybackField {
    ApplicationId,
    ApplicationName,
    ProcessBinary,
    NodeName,
    MediaName,
}

impl PlaybackField {
    pub const ALL: [Self; 5] = [
        Self::ApplicationId,
        Self::ApplicationName,
        Self::ProcessBinary,
        Self::NodeName,
        Self::MediaName,
    ];
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord, Serialize, Deserialize)]
pub struct PlaybackExclusion {
    pub field: PlaybackField,
    #[serde(default)]
    pub pattern: bool,
    pub value: String,
}

#[derive(Debug)]
struct CompiledRule {
    rule: PlaybackExclusion,
    matcher: Option<WildMatch>,
}

#[derive(Clone, Debug, Default, Deserialize)]
#[serde(try_from = "Vec<PlaybackExclusion>")]
pub struct PlaybackExclusions(Arc<[CompiledRule]>);

impl PlaybackExclusions {
    pub fn new(mut rules: Vec<PlaybackExclusion>) -> Result<Self, String> {
        rules.retain(|rule| !rule.value.is_empty());
        if rules.iter().any(|rule| {
            rule.value.len() > MAX_PLAYBACK_EXCLUSION_BYTES || rule.value.contains('\0')
        }) {
            return Err(format!(
                "playback exclusions must contain at most {MAX_PLAYBACK_EXCLUSION_BYTES} bytes and no NUL"
            ));
        }
        rules.sort_unstable();
        rules.dedup();
        if rules
            .chunk_by(|a, b| a.field == b.field)
            .any(|group| group.len() > MAX_RULES_PER_FIELD)
        {
            return Err(format!(
                "at most {MAX_RULES_PER_FIELD} playback exclusions per field are allowed"
            ));
        }
        Ok(Self(
            rules
                .into_iter()
                .map(|rule| CompiledRule {
                    matcher: rule.pattern.then(|| WildMatch::new(&rule.value)),
                    rule,
                })
                .collect(),
        ))
    }

    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }

    pub fn rules(&self) -> impl Iterator<Item = &PlaybackExclusion> {
        self.0.iter().map(|entry| &entry.rule)
    }

    pub fn matches(&self, field: PlaybackField, value: &str) -> bool {
        if value.is_empty() {
            return false;
        }
        let start = self.0.partition_point(|entry| entry.rule.field < field);
        self.0[start..]
            .iter()
            .take_while(|entry| entry.rule.field == field)
            .any(|entry| match &entry.matcher {
                Some(pattern) => pattern.matches(value),
                None => entry.rule.value == value,
            })
    }
}

impl PartialEq for PlaybackExclusions {
    fn eq(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.0, &other.0) || self.rules().eq(other.rules())
    }
}

impl Eq for PlaybackExclusions {}

impl TryFrom<Vec<PlaybackExclusion>> for PlaybackExclusions {
    type Error = String;

    fn try_from(rules: Vec<PlaybackExclusion>) -> Result<Self, Self::Error> {
        Self::new(rules)
    }
}

impl Serialize for PlaybackExclusions {
    fn serialize<S: Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
        serializer.collect_seq(self.rules())
    }
}
