// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     When the engine hangs, and when it starts again
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! No clock is trusted for "how long did the engine need": after sleep, a stopped virtual machine or a debugger the clock
//! has moved and the engine had no chance to work. So waiting is cut into slices, and a slice never counts for more than
//! its own length.

/// Length of a slice in milliseconds.
pub const SLICE: u32 = 100;
/// A request must be answered within this time.
pub const REQUEST: u32 = 500;
/// A device that needs longer than this to open or close counts as failed. Some need seconds after sleep.
pub const DEVICE: u32 = 10_000;
/// A running endpoint must make progress within this time.
pub const PROGRESS: u32 = 2000;

/// Watches a number that has to change while something runs.
#[derive(Debug, Default)]
pub struct Watch {
    last: u64,
    slices: u32,
}

impl Watch {
    /// Call once for each slice. `true`: no progress for too long. `mark` is `None` while nothing runs.
    pub fn slice(&mut self, mark: Option<u64>) -> bool {
        match mark {
            Some(m) if m == self.last => self.slices = self.slices.saturating_add(1),
            _ => self.slices = 0,
        }
        self.last = mark.unwrap_or(self.last);
        self.slices >= PROGRESS / SLICE
    }
}

const MINUTE: u64 = 60_000;
const WINDOW: u64 = 10 * MINUTE;
const DELAYS: [u64; 4] = [250, 1_000, 4_000, 15_000];

/// Remembers when the engine failed. Times are milliseconds of a counter that only grows.
#[derive(Debug, Default)]
pub struct Failures {
    /// the last five, newest first
    at: [Option<u64>; 5],
}

impl Failures {
    /// The engine ended by itself or was ended because it hung. An end that the service wanted does not count.
    pub fn add(&mut self, now: u64) {
        self.at.rotate_right(1);
        if let Some(first) = self.at.first_mut() {
            *first = Some(now);
        }
    }

    /// The earliest time for the next start.
    pub fn next_start(&self, now: u64) -> u64 {
        let recent = self.at.iter().flatten().filter(|t| now.saturating_sub(**t) < WINDOW).fold(0usize, |n, _| n.saturating_add(1));
        let last = self.at.first().copied().flatten().unwrap_or(0);
        match recent.checked_sub(1) {
            None => 0,
            Some(n) => last.saturating_add(DELAYS.get(n).copied().unwrap_or(WINDOW)),
        }
    }
}

/// For work that others can ask for as often as they like.
#[derive(Debug, Default)]
pub struct Rarely(Option<u64>);

impl Rarely {
    /// True at most once in `pause` milliseconds.
    pub fn is_due(&mut self, now: u64, pause: u64) -> bool {
        let due = self.0.is_none_or(|t| now.saturating_sub(t) >= pause);
        if due {
            self.0 = Some(now);
        }
        due
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn watch() {
        let mut w = Watch::default();
        for i in 1..100 {
            assert!(!w.slice(Some(i)));
        }
        for _ in 0..19 {
            assert!(!w.slice(Some(99)));
        }
        assert!(w.slice(Some(99)), "2 s without progress");
        assert!(!w.slice(None), "nothing runs");
        for _ in 0..100 {
            assert!(!w.slice(None));
        }
        for _ in 0..19 {
            assert!(!w.slice(Some(99)), "counts from the new start");
        }
        assert!(!w.slice(Some(100)));
    }

    #[test]
    fn many_requests_and_little_work() {
        let mut r = Rarely::default();
        let done = (0..10_000).filter(|now| r.is_due(*now, 2000)).count();
        assert_eq!(done, 5);
    }

    #[test]
    fn delays() {
        let mut f = Failures::default();
        assert_eq!(f.next_start(5), 0);
        let mut now = 1_000_000;
        for d in [250, 1_000, 4_000, 15_000] {
            f.add(now);
            assert_eq!(f.next_start(now), now + d);
            now = f.next_start(now);
        }
        f.add(now);
        assert_eq!(f.next_start(now), now + WINDOW, "five ends in ten minutes");
        let later = now + WINDOW;
        assert_eq!(f.next_start(later), 0, "all forgotten");
        f.add(later);
        assert_eq!(f.next_start(later), later + 250);
    }

    #[test]
    fn slow_failures_do_not_add_up() {
        let mut f = Failures::default();
        for i in 0..50 {
            let now = i * WINDOW;
            f.add(now);
            assert_eq!(f.next_start(now), now + 250);
        }
    }
}
