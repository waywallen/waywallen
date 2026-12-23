use super::pulse::{
    list_playback_streams, CaptureError, PlaybackStreamInfo, PulsePlaybackObserver,
    PulsePlaybackStream,
};
use crate::settings::{PlaybackExclusions, PlaybackField, MAX_PLAYBACK_EXCLUSION_BYTES};
use crate::wallframe::renderer_manager::RendererProcessOwnershipSnapshot;

pub trait PlaybackObserverBackend: Send {
    fn snapshot(&mut self) -> Result<&[PulsePlaybackStream], CaptureError>;
}

impl PlaybackObserverBackend for PulsePlaybackObserver {
    fn snapshot(&mut self) -> Result<&[PulsePlaybackStream], CaptureError> {
        PulsePlaybackObserver::snapshot(self)
    }
}

impl PlaybackStreamInfo {
    fn value(&self, field: PlaybackField) -> &str {
        match field {
            PlaybackField::ApplicationId => &self.application_id,
            PlaybackField::ApplicationName => &self.application_name,
            PlaybackField::ProcessBinary => &self.process_binary,
            PlaybackField::NodeName => &self.node_name,
            PlaybackField::MediaName => &self.media_name,
        }
    }

    fn excluded(&self, rules: &PlaybackExclusions) -> bool {
        !rules.is_empty()
            && PlaybackField::ALL
                .into_iter()
                .any(|field| rules.matches(field, self.value(field)))
    }

    fn selectable(mut self) -> Option<Self> {
        // Long values can still match patterns but cannot become exact rules.
        let mut available = false;
        for value in [
            &mut self.application_id,
            &mut self.application_name,
            &mut self.process_binary,
            &mut self.node_name,
            &mut self.media_name,
        ] {
            if value.len() > MAX_PLAYBACK_EXCLUSION_BYTES {
                *value = String::new();
            } else if !value.is_empty() {
                available = true;
            }
        }
        available.then_some(self)
    }
}

fn process_group(pid: i32) -> Option<i32> {
    let group = unsafe { libc::getpgid(pid) };
    (group > 0).then_some(group)
}

fn renderer_owns(
    stream: &PulsePlaybackStream,
    ownership: &RendererProcessOwnershipSnapshot,
    process_group_for: &mut impl FnMut(i32) -> Option<i32>,
) -> bool {
    stream.process_id > 0
        && process_group_for(stream.process_id)
            .is_some_and(|group| ownership.owns_process_group(group))
}

/// Returns current external sink inputs for the rule picker, including inactive
/// and already excluded streams. Opens a short-lived blocking connection.
pub fn list_external_playback_streams(
    ownership: &RendererProcessOwnershipSnapshot,
) -> Result<Vec<PlaybackStreamInfo>, CaptureError> {
    Ok(external_streams_with(
        list_playback_streams()?,
        ownership,
        process_group,
    ))
}

fn external_streams_with(
    streams: Vec<PulsePlaybackStream>,
    ownership: &RendererProcessOwnershipSnapshot,
    mut process_group_for: impl FnMut(i32) -> Option<i32>,
) -> Vec<PlaybackStreamInfo> {
    streams
        .into_iter()
        .filter(|stream| !renderer_owns(stream, ownership, &mut process_group_for))
        .filter_map(|stream| stream.info.selectable())
        .collect()
}

/// Sink-input indices of the streams that belong to renderer processes.
pub fn renderer_stream_indices(
    streams: &[PulsePlaybackStream],
    ownership: &RendererProcessOwnershipSnapshot,
) -> Vec<u32> {
    renderer_stream_indices_with(streams, ownership, process_group)
}

fn renderer_stream_indices_with(
    streams: &[PulsePlaybackStream],
    ownership: &RendererProcessOwnershipSnapshot,
    mut process_group_for: impl FnMut(i32) -> Option<i32>,
) -> Vec<u32> {
    streams
        .iter()
        .filter(|stream| renderer_owns(stream, ownership, &mut process_group_for))
        .map(|stream| stream.index)
        .collect()
}

pub fn has_external_playback(
    streams: &[PulsePlaybackStream],
    ownership: &RendererProcessOwnershipSnapshot,
    exclusions: &PlaybackExclusions,
) -> bool {
    has_external_playback_with(streams, ownership, exclusions, process_group)
}

fn has_external_playback_with(
    streams: &[PulsePlaybackStream],
    ownership: &RendererProcessOwnershipSnapshot,
    exclusions: &PlaybackExclusions,
    mut process_group_for: impl FnMut(i32) -> Option<i32>,
) -> bool {
    streams.iter().any(|stream| {
        stream.corked == 0
            && stream.muted == 0
            && stream.has_nonzero_volume != 0
            && !renderer_owns(stream, ownership, &mut process_group_for)
            && !stream.info.excluded(exclusions)
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::settings::PlaybackExclusion;

    fn stream(process_id: i32) -> PulsePlaybackStream {
        PulsePlaybackStream {
            index: process_id as u32,
            process_id,
            corked: 0,
            muted: 0,
            has_nonzero_volume: 1,
            ..Default::default()
        }
    }

    #[test]
    fn active_owned_process_group_is_ignored() {
        let ownership = RendererProcessOwnershipSnapshot::from_process_groups([42]);
        assert!(!has_external_playback_with(
            &[stream(7)],
            &ownership,
            &PlaybackExclusions::default(),
            |_| Some(42)
        ));
    }

    #[test]
    fn active_process_from_different_group_is_external() {
        let ownership = RendererProcessOwnershipSnapshot::from_process_groups([42]);
        assert!(has_external_playback_with(
            &[stream(7)],
            &ownership,
            &PlaybackExclusions::default(),
            |_| Some(77)
        ));
    }

    #[test]
    fn missing_process_identity_is_external() {
        let ownership = RendererProcessOwnershipSnapshot::default();
        assert!(has_external_playback_with(
            &[stream(0)],
            &ownership,
            &PlaybackExclusions::default(),
            |_| None
        ));
    }

    #[test]
    fn renderer_streams_are_selected_by_process_group() {
        let ownership = RendererProcessOwnershipSnapshot::from_process_groups([42]);
        let streams = [stream(7), stream(8), stream(0)];
        let owned = renderer_stream_indices_with(&streams, &ownership, |pid| match pid {
            7 => Some(42),
            _ => Some(77),
        });
        assert_eq!(owned, vec![7]);
    }

    #[test]
    fn streams_without_a_known_process_are_never_routed() {
        let ownership = RendererProcessOwnershipSnapshot::from_process_groups([42]);
        let streams = [stream(0), stream(9)];
        let owned = renderer_stream_indices_with(&streams, &ownership, |_| None);
        assert!(owned.is_empty());
    }

    #[test]
    fn corked_muted_and_zero_volume_streams_are_inactive() {
        let ownership = RendererProcessOwnershipSnapshot::default();
        let mut corked = stream(1);
        corked.corked = 1;
        let mut muted = stream(2);
        muted.muted = 1;
        let mut zero = stream(3);
        zero.has_nonzero_volume = 0;
        assert!(!has_external_playback_with(
            &[corked, muted, zero],
            &ownership,
            &PlaybackExclusions::default(),
            |_| Some(9),
        ));
    }

    fn exclusions(field: PlaybackField, value: &str, pattern: bool) -> PlaybackExclusions {
        PlaybackExclusions::new(vec![PlaybackExclusion {
            field,
            value: value.into(),
            pattern,
        }])
        .unwrap()
    }

    #[test]
    fn playback_exclusion_matches_the_selected_field_even_without_pid() {
        let ownership = RendererProcessOwnershipSnapshot::default();
        let mut input = stream(0);
        input.info = PlaybackStreamInfo {
            application_id: "org.example.player".into(),
            application_name: "Player".into(),
            process_binary: "player".into(),
            node_name: "effect_output.virtual-surround-manager".into(),
            media_name: "Track *?".into(),
        };
        let streams = [input, stream(0)];
        for field in PlaybackField::ALL {
            let rules = exclusions(field, streams[0].info.value(field), false);
            assert!(!has_external_playback(&streams[..1], &ownership, &rules));
            assert!(has_external_playback(&streams, &ownership, &rules));
        }
        let rules = exclusions(PlaybackField::NodeName, "Player", false);
        assert!(has_external_playback(&streams[..1], &ownership, &rules));
        let rules = exclusions(PlaybackField::NodeName, "*", true);
        assert!(has_external_playback(&streams[1..], &ownership, &rules));
    }

    #[test]
    fn playback_exclusion_long_values_match_in_full_and_are_not_offered_as_prefixes() {
        let mut input = stream(0);
        let prefix = "x".repeat(MAX_PLAYBACK_EXCLUSION_BYTES);
        input.info.media_name = format!("{prefix} 👋");
        input.info.application_name = "Player".into();
        let ownership = RendererProcessOwnershipSnapshot::default();
        let rules = exclusions(PlaybackField::MediaName, &prefix, false);
        let streams = [input];
        assert!(has_external_playback(&streams, &ownership, &rules));
        let rules = exclusions(PlaybackField::MediaName, "* 👋", true);
        assert!(!has_external_playback(&streams, &ownership, &rules));
        let selected = external_streams_with(streams.into(), &ownership, |_| None);
        assert_eq!(selected.len(), 1);
        assert_eq!(selected[0].application_name, "Player");
        assert!(selected[0].media_name.is_empty());
    }

    #[test]
    fn playback_exclusion_picker_skips_owned_and_anonymous_but_keeps_inactive_streams() {
        let ownership = RendererProcessOwnershipSnapshot::from_process_groups([42]);
        let mut owned = stream(7);
        owned.info.node_name = "renderer".into();
        let mut external = stream(0);
        external.corked = 1;
        external.info.node_name = "player".into();
        let streams = vec![owned, external, stream(9)];
        let group = |pid| (pid == 7).then_some(42);
        assert_eq!(
            renderer_stream_indices_with(&streams, &ownership, group),
            vec![7]
        );
        let selected = external_streams_with(streams, &ownership, group);
        assert_eq!(selected.len(), 1);
        assert_eq!(selected[0].node_name, "player");
    }
}
