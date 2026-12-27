//! The track of a recording made outside Rust: its sounds joined, mixed and freed of the pauses, and later its speed.
use std::ffi::c_char;
use std::slice;

use sound_mixer::tempo::{Frame, Tempo};
use sound_mixer::{Break, Track, CHUNK_FRAMES};

use crate::panic::guard;
use crate::text::write_text;

/// The caller's buffer in jb_sound_mixer_next holds this many frames.
const CHUNK: usize = 960;
const _: () = assert!(CHUNK as i64 == CHUNK_FRAMES);

/// One lane for each volume; 1 leaves a sound as it is.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_new(gains: *const f32, count: usize) -> *mut Track {
    guard(std::ptr::null_mut(), || Box::into_raw(Box::new(Track::new(slice::from_raw_parts(gains, count)))))
}

#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_free(mixer: *mut Track) {
    guard((), || {
        if !mixer.is_null() {
            drop(Box::from_raw(mixer));
        }
    })
}

/// Interleaved stereo. `begin` is where the device says it belongs, NaN when it does not say; `arrived` goes by its
/// arrival. `reopened`: nothing ties it to what came before.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_place(mixer: *mut Track, lane: usize, pcm: *const f32, frames: usize, begin: f64, arrived: f64, reopened: bool) {
    guard((), || {
        let break_before = if reopened { Break::Reopened } else { Break::None };
        let pcm = slice::from_raw_parts(pcm.cast(), frames);
        let mixer = &mut *mixer;
        mixer.lanes[lane].timeline.place(pcm, (!begin.is_nan()).then_some(begin), arrived, break_before);
    })
}

#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_pause(mixer: *mut Track, at: i64) {
    guard((), || (*mixer).pause(at))
}

#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_resume(mixer: *mut Track, at: i64) {
    guard((), || (*mixer).resume(at))
}

/// Whether the lane has all the sound a recording that ends at `end` needs.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_complete(mixer: *const Track, lane: usize, end: i64) -> bool {
    guard(true, || {
        let mixer = &*mixer;
        mixer.lanes[lane].timeline.end() >= mixer.needed(end)
    })
}

/// The next sound before `until` as interleaved stereo, and the frame of the track it starts at; returns its frames, 0
/// when there is none left.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_next(mixer: *mut Track, until: i64, pcm: *mut i16, start: *mut i64) -> usize {
    guard(0, || {
        let Some((samples, begin)) = (*mixer).next(until) else { return 0 };
        slice::from_raw_parts_mut(pcm, CHUNK * 2)[..samples.len()].copy_from_slice(samples);
        *start = begin;
        samples.len() / 2
    })
}

/// What happened to a lane's sound, for the log.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_mixer_counts(mixer: *const Track, lane: usize, text: *mut c_char, text_len: usize) {
    guard((), || {
        let mixer = &*mixer;
        let (lane, written) = (&mixer.lanes[lane], mixer.written);
        let counts = &lane.timeline.counts;
        write_text(&format!(
            "\"gain\":{},\"submitted_frames\":{written},\"packets\":{},\"missing_frames_filled_silence\":{},\"overwritten_frames\":{},\"late_frames_discarded\":{},\"realigned\":{},\"clock_corrections\":{}",
            lane.gain, counts.packets, counts.silence, counts.overwritten, counts.late, counts.realigned, counts.corrections), text, text_len);
    })
}

/// A sound played faster or slower at its own pitch.
pub struct JbSoundTempo {
    tempo: Tempo,
    output: Vec<Frame>,
}

#[no_mangle]
pub extern "C" fn jb_sound_tempo_new(rate: f64) -> *mut JbSoundTempo {
    guard(std::ptr::null_mut(), || Box::into_raw(Box::new(JbSoundTempo { tempo: Tempo::new(rate), output: Vec::new() })))
}

#[no_mangle]
pub unsafe extern "C" fn jb_sound_tempo_free(tempo: *mut JbSoundTempo) {
    guard((), || {
        if !tempo.is_null() {
            drop(Box::from_raw(tempo));
        }
    })
}

/// Hands out what `change` puts into the output.
unsafe fn output_of(tempo: *mut JbSoundTempo, count: *mut usize, change: impl FnOnce(&mut Tempo, &mut Vec<Frame>)) -> *const i16 {
    *count = 0;
    let JbSoundTempo { tempo, output } = &mut *tempo;
    output.clear();
    change(tempo, output);
    *count = output.len();
    output.as_ptr().cast()
}

/// Takes interleaved stereo and returns the `count` frames that are ready, valid until the next call.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_tempo_push(tempo: *mut JbSoundTempo, pcm: *const i16, frames: usize, count: *mut usize) -> *const i16 {
    guard(std::ptr::null(), || output_of(tempo, count, |tempo, output| tempo.push(slice::from_raw_parts(pcm.cast(), frames), output)))
}

/// The frames still to come, as push returns them. All together are as long as what was taken divided by the speed.
#[no_mangle]
pub unsafe extern "C" fn jb_sound_tempo_finish(tempo: *mut JbSoundTempo, count: *mut usize) -> *const i16 {
    guard(std::ptr::null(), || output_of(tempo, count, |tempo, output| tempo.finish(output)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn two_sounds_come_out_as_one_without_the_pause() {
        unsafe {
            let mixer = jb_sound_mixer_new([1.0f32, 2.0].as_ptr(), 2);
            let (first, second) = (vec![0.25f32; 3_000 * 2], vec![0.125f32; 1_000 * 2]);
            jb_sound_mixer_place(mixer, 0, first.as_ptr(), 3_000, 0.0, 0.0, false);
            // Without a time of its own it goes by its arrival.
            jb_sound_mixer_place(mixer, 1, second.as_ptr(), 1_000, f64::NAN, 500.0, true);
            jb_sound_mixer_pause(mixer, 1_000);
            assert!(jb_sound_mixer_complete(mixer, 1, 9_000) && jb_sound_mixer_complete(mixer, 0, 9_000));
            jb_sound_mixer_resume(mixer, 1_200);
            assert!(!jb_sound_mixer_complete(mixer, 1, 1_501) && jb_sound_mixer_complete(mixer, 1, 1_500));
            let (mut output, mut chunk, mut start) = (Vec::<i16>::new(), [0i16; CHUNK * 2], -1);
            loop {
                let frames = jb_sound_mixer_next(mixer, 2_000, chunk.as_mut_ptr(), &mut start);
                if frames == 0 { break; }
                assert_eq!(start as usize, output.len() / 2);
                output.extend(&chunk[..frames * 2]);
            }
            let expected: Vec<i16> = (0..2_000).filter(|at| !(1_000..1_200).contains(at))
                .flat_map(|at| [if (500..1_500).contains(&at) { 16_384 } else { 8_192 }; 2]).collect();
            assert_eq!(output, expected);
            let mut text = [0 as c_char; 512];
            jb_sound_mixer_counts(mixer, 1, text.as_mut_ptr(), text.len());
            let text = std::ffi::CStr::from_ptr(text.as_ptr()).to_str().unwrap();
            assert!(text.starts_with("\"gain\":2,\"submitted_frames\":1800,\"packets\":1,"), "{text}");
            jb_sound_mixer_free(mixer);
        }
    }

    #[test]
    fn a_sound_twice_as_fast_is_half_as_long() {
        unsafe {
            let pcm: Vec<i16> = (0..9_600).flat_map(|at| [at, -at]).collect();
            let tempo = jb_sound_tempo_new(2.0);
            let (mut count, mut output) = (0, Vec::<i16>::new());
            for part in pcm.chunks(4_800 * 2) {
                let ready = jb_sound_tempo_push(tempo, part.as_ptr(), part.len() / 2, &mut count);
                output.extend(slice::from_raw_parts(ready, count * 2));
            }
            assert!(!output.is_empty() && output.len() < 4_800 * 2);
            let rest = jb_sound_tempo_finish(tempo, &mut count);
            output.extend(slice::from_raw_parts(rest, count * 2));
            assert_eq!(output.len(), 4_800 * 2);
            // It begins as it was.
            assert_eq!(output[..2_000], pcm[..2_000]);
            jb_sound_tempo_free(tempo);
            jb_sound_tempo_free(std::ptr::null_mut());
        }
    }
}
