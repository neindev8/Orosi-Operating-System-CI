// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     Requests that wait for the hub
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! Programs take turns: the second waiting request of a program comes after the first one of every other program.

// `enumerate`, `position` and `count` can panic when their number overflows, so they are not used outside of tests.
use crate::limits::{Full, Limits, Use, Who, REQUESTS, REQUEST_SHARES};

enum Place<Q, R> {
    Free,
    Waiting { process: u64, turn: u64, order: u64, request: Q },
    /// The hub works on it.
    Taken { process: u64, turn: u64, order: u64 },
    /// It could not be answered yet, and it keeps its turn.
    Later { process: u64, turn: u64, order: u64, request: Q },
    Answered(R),
}

pub struct Queue<Q, R> {
    places: [Place<Q, R>; REQUESTS],
    limits: Limits<REQUESTS>,
    /// turn of the request that was taken last
    turn: u64,
    order: u64,
    closed: bool,
}

impl<Q, R> Queue<Q, R> {
    pub const fn new() -> Self {
        Self { places: [const { Place::Free }; REQUESTS], limits: Limits::new(&REQUEST_SHARES), turn: 0, order: 0, closed: false }
    }

    /// The number of the place, which the caller needs for its answer. `None`: too many are waiting, or the queue is closed.
    pub fn put(&mut self, who: Who, request: Q) -> Option<usize> {
        if self.closed {
            return None;
        }
        let (at, _) = (0..REQUESTS).zip(&self.places).find(|(_, p)| matches!(p, Place::Free))?;
        match self.limits.take(at as u64, who, Use::default()) {
            Ok(()) => {}
            Err(Full::Count | Full::Memory) => return None,
        }
        let last = self.places.iter().filter_map(|p| match p {
            Place::Waiting { process, turn, .. } | Place::Later { process, turn, .. } if *process == who.process => Some(*turn),
            _ => None,
        });
        let turn = last.max().map_or(self.turn, |t| t.saturating_add(1));
        self.order = self.order.saturating_add(1);
        if let Some(p) = self.places.get_mut(at) {
            *p = Place::Waiting { process: who.process, turn, order: self.order, request };
        }
        Some(at)
    }

    /// The next request, for the hub.
    pub fn take(&mut self) -> Option<(usize, Q)> {
        let next = (0..REQUESTS).zip(&self.places).filter_map(|(at, p)| match p {
            Place::Waiting { turn, order, .. } => Some((*turn, *order, at)),
            _ => None,
        });
        let (turn, _, at) = next.min()?;
        // one that was put back can have an earlier turn
        self.turn = self.turn.max(turn);
        let place = self.places.get_mut(at)?;
        match core::mem::replace(place, Place::Free) {
            Place::Waiting { process, turn, order, request } => {
                *place = Place::Taken { process, turn, order };
                Some((at, request))
            }
            _ => None,
        }
    }

    /// Puts a request aside that has no answer yet. Others go on.
    pub fn later(&mut self, at: usize, request: Q) {
        if let Some(p) = self.places.get_mut(at) {
            if let Place::Taken { process, turn, order } = *p {
                *p = Place::Later { process, turn, order, request };
            }
        }
    }

    /// What was put aside is taken again.
    pub fn again(&mut self) {
        for p in &mut self.places {
            *p = match core::mem::replace(p, Place::Free) {
                Place::Later { process, turn, order, request } => Place::Waiting { process, turn, order, request },
                other => other,
            };
        }
    }

    pub fn answer(&mut self, at: usize, reply: R) {
        if let Some(p @ Place::Taken { .. }) = self.places.get_mut(at) {
            *p = Place::Answered(reply);
        }
    }

    /// Frees the place. `None` if there is no answer yet.
    pub fn finish(&mut self, at: usize) -> Option<R> {
        let p = self.places.get_mut(at)?;
        if !matches!(p, Place::Answered(_)) {
            return None;
        }
        self.limits.give_back(at as u64);
        match core::mem::replace(p, Place::Free) {
            Place::Answered(r) => Some(r),
            _ => None,
        }
    }

    /// Nothing more is taken in. What waits already is still answered.
    pub fn close(&mut self) {
        self.closed = true;
    }
}

impl<Q, R> Default for Queue<Q, R> {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::vec::Vec;

    fn who(process: u64, user: &[u8], weak: bool) -> Who<'_> {
        Who { process, user, weak }
    }

    #[test]
    fn answers_go_back() {
        let mut q = Queue::new();
        let a = q.put(who(1, b"a", false), "a").unwrap();
        assert_eq!(q.finish(a), None);
        let (at, r) = q.take().unwrap();
        assert_eq!((at, r), (a, "a"));
        assert_eq!(q.finish(a), None);
        assert!(q.take().is_none());
        q.answer(a, 5);
        q.answer(a, 6);
        assert_eq!(q.finish(a), Some(5));
        assert_eq!(q.finish(a), None);
        q.answer(999, 1);
    }

    #[test]
    fn programs_take_turns() {
        let mut q: Queue<_, ()> = Queue::new();
        for i in 0..4 {
            q.put(who(1, b"a", false), (1, i)).unwrap();
        }
        for i in 0..3 {
            q.put(who(2, b"b", false), (2, i)).unwrap();
        }
        q.put(who(3, b"c", false), (3, 0)).unwrap();
        let first: Vec<_> = (0..3).map(|_| q.take().unwrap().1).collect();
        assert_eq!(first, [(1, 0), (2, 0), (3, 0)]);
        // a program that comes later and asks once does not wait behind the whole queue of another one
        q.put(who(4, b"d", false), (4, 0)).unwrap();
        assert_eq!(q.take().unwrap().1, (4, 0));
        let rest: Vec<_> = core::iter::from_fn(|| q.take().map(|r| r.1)).collect();
        assert_eq!(rest, [(1, 1), (2, 1), (1, 2), (2, 2), (1, 3)]);
    }

    #[test]
    fn what_is_put_aside_keeps_its_place_and_its_turn() {
        let mut q = Queue::new();
        let a = q.put(who(1, b"a", false), 1).unwrap();
        q.put(who(1, b"a", false), 2).unwrap();
        q.put(who(2, b"b", false), 3).unwrap();
        assert_eq!(q.take(), Some((a, 1)));
        q.later(a, 1);
        q.later(a, 9);
        assert_eq!((q.take().unwrap().1, q.take().unwrap().1, q.take()), (3, 2, None));
        assert_eq!(q.finish(a), None);
        q.put(who(3, b"c", false), 4).unwrap();
        q.again();
        assert_eq!(q.take(), Some((a, 1)), "before those that came later");
        q.answer(a, 5);
        q.again();
        assert_eq!((q.take().unwrap().1, q.take(), q.finish(a)), (4, None, Some(5)));
    }

    #[test]
    fn limits() {
        let mut q: Queue<_, ()> = Queue::new();
        let fill = |q: &mut Queue<_, ()>, w: Who| (0..).take_while(|_| q.put(w, 0).is_some()).count();
        assert_eq!(fill(&mut q, who(1, b"a", false)), 8);
        assert_eq!(fill(&mut q, who(2, b"a", true)), 4);
        assert_eq!((3..20).map(|p| fill(&mut q, who(p, b"a", true))).sum::<usize>(), 8);
        assert_eq!((20..40).map(|p| fill(&mut q, who(p, b"a", false))).sum::<usize>(), 12);
        assert_eq!((40..90).map(|p| fill(&mut q, who(p, &p.to_le_bytes(), false))).sum::<usize>(), 96);
        assert_eq!(q.places.iter().filter(|p| matches!(p, Place::Free)).count(), 0);
        while let Some((at, _)) = q.take() {
            q.answer(at, ());
            q.finish(at).unwrap();
        }
        assert_eq!(fill(&mut q, who(1, b"a", false)), 8);
        q.close();
        assert_eq!(q.put(who(99, b"z", false), 0), None);
        assert!(q.take().is_some());
    }
}
