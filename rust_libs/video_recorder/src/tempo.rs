//! 变速不变调：把声音切成小段重新拼接，接缝选在波形最像的位置。

/// 每声道的采样数，按 48 kHz 计：每段 40 毫秒，接缝 10 毫秒，在 15 毫秒内找最像的位置。
const SEGMENT: usize = 1920;
const OVERLAP: usize = 480;
const SEARCH: usize = 720;

pub type Frame = [i16; 2];

pub struct Tempo {
    rate: f64,
    input: Vec<Frame>,
    /// 上一段留下、要和下一段开头淡入淡出的部分；开头时为空。
    tail: Vec<Frame>,
    /// 每段跨过的输入不是整数，余数留到下一段。
    remainder: f64,
    received: u64,
    produced: u64,
}

impl Tempo {
    pub fn new(rate: f64) -> Self {
        Self { rate, input: Vec::new(), tail: Vec::new(), remainder: 0.0, received: 0, produced: 0 }
    }

    pub fn push(&mut self, frames: &[Frame], output: &mut Vec<Frame>) {
        self.received += frames.len() as u64;
        if self.rate == 1.0 {
            self.produced += frames.len() as u64;
            output.extend_from_slice(frames);
            return;
        }
        self.input.extend_from_slice(frames);
        let mut used = 0;
        let stride = (SEGMENT - OVERLAP) as f64 * self.rate;
        while self.input.len() - used >= (SEARCH + SEGMENT).max(stride.ceil() as usize + 1) {
            let input = &self.input[used..];
            let start = if self.tail.is_empty() { 0 } else { best_start(input, &self.tail) };
            let segment = &input[start..start + SEGMENT];
            let before = output.len();
            if self.tail.is_empty() {
                output.extend_from_slice(&segment[..SEGMENT - OVERLAP]);
            } else {
                output.extend(self.tail.iter().zip(segment).enumerate().map(|(at, (old, new))| fade(*old, *new, at)));
                output.extend_from_slice(&segment[OVERLAP..SEGMENT - OVERLAP]);
            }
            self.produced += (output.len() - before) as u64;
            self.tail = segment[SEGMENT - OVERLAP..].to_vec();
            let step = stride + self.remainder;
            self.remainder = step.fract();
            used += step as usize;
        }
        self.input.drain(..used);
    }

    /// 交出余下的声音，总长正好是输入除以速度。
    pub fn finish(&mut self, output: &mut Vec<Frame>) {
        let target = (self.received as f64 / self.rate).round() as u64;
        if self.produced < target {
            let silence = vec![[0; 2]; SEARCH + SEGMENT * 3];
            let received = self.received;
            while self.produced < target { self.push(&silence, output); }
            self.received = received;
        }
        output.truncate(output.len() - ((self.produced - target) as usize).min(output.len()));
        self.produced = target;
        self.input.clear();
    }
}

fn fade(old: Frame, new: Frame, at: usize) -> Frame {
    let mix = |a: i16, b: i16| ((i32::from(a) * (OVERLAP - at) as i32 + i32::from(b) * at as i32) / OVERLAP as i32) as i16;
    [mix(old[0], new[0]), mix(old[1], new[1])]
}

fn best_start(input: &[Frame], tail: &[Frame]) -> usize {
    let mono = |frame: &Frame| f32::from(frame[0]) + f32::from(frame[1]);
    let wanted: Vec<f32> = tail.iter().map(mono).collect();
    let heard: Vec<f32> = input[..SEARCH + OVERLAP].iter().map(mono).collect();
    let likeness = |start: usize| {
        let (mut product, mut energy) = (0.0f32, 1.0f32);
        for (a, b) in wanted.iter().zip(&heard[start..start + OVERLAP]) { product += a * b; energy += b * b; }
        product / energy.sqrt()
    };
    let best = |starts: &mut dyn Iterator<Item = usize>| starts.map(|at| (at, likeness(at)))
        .fold((0, f32::MIN), |best, next| if next.1 > best.1 { next } else { best }).0;
    let near = best(&mut (0..=SEARCH).step_by(6));
    best(&mut (near.saturating_sub(5)..=(near + 5).min(SEARCH)))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tone(frames: usize) -> Vec<Frame> {
        (0..frames).map(|at| {
            let value = ((at as f64 / 48_000.0 * 440.0 * std::f64::consts::TAU).sin() * 8000.0) as i16;
            [value, -value / 2]
        }).collect()
    }

    fn changed(rate: f64, chunk: usize) -> Vec<Frame> {
        let (mut tempo, mut output) = (Tempo::new(rate), Vec::new());
        for part in tone(96_000).chunks(chunk) { tempo.push(part, &mut output); }
        tempo.finish(&mut output);
        output
    }

    #[test]
    fn a_changed_speed_keeps_the_pitch_and_the_loudness() {
        for rate in [0.5, 0.75, 1.0, 1.25, 1.5, 2.0] {
            let output = changed(rate, 1024);
            assert_eq!(output.len(), (96_000.0 / rate).round() as usize, "{rate}");
            // 结尾一段混有补上的静音。
            let heard = &output[..output.len() - 4800];
            let crossings = heard.windows(2).filter(|pair| pair[0][0] < 0 && pair[1][0] >= 0).count();
            let pitch = crossings as f64 / (heard.len() as f64 / 48_000.0);
            assert!((pitch - 440.0).abs() < 4.0, "{rate}: {pitch}");
            for second in heard.chunks_exact(4800) {
                let peak = second.iter().map(|frame| frame[0]).max().unwrap();
                assert!((7000..=8100).contains(&peak), "{rate}: {peak}");
            }
        }
    }

    #[test]
    fn the_size_of_the_pieces_does_not_matter() {
        assert_eq!(changed(1.5, 1024), changed(1.5, 96_000));
        assert_eq!(changed(0.5, 7), changed(0.5, 4096));
    }

    #[test]
    fn silence_and_nothing_come_out_as_they_are() {
        let (mut tempo, mut output) = (Tempo::new(2.0), Vec::new());
        tempo.finish(&mut output);
        assert!(output.is_empty());
        tempo.push(&vec![[0; 2]; 48_000], &mut output);
        tempo.finish(&mut output);
        assert_eq!(output, vec![[0; 2]; 24_000]);
    }
}
