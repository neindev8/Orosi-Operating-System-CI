// PROJECT:     Orosi audio engine
// LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
// PURPOSE:     How much one program, one user and all together may use
// COPYRIGHT:   Copyright 2026 Leeway Open Software

//! Weaker callers (restricted, below medium integrity, in an AppContainer) count for their user like everybody, and in
//! addition have a smaller limit of their own. So a page in a browser cannot use up the sound of the user.
//! The last part of everything is kept for users who have only little, so a few users cannot shut out the next one.

/// Streams of all programs together.
pub const STREAMS: usize = 256;
/// Requests of all programs together.
pub const REQUESTS: usize = 128;
/// Length of the longest user id (a SID).
pub const USER_BYTES: usize = 68;

/// What one stream uses.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Use {
    pub shared: u64,
    pub engine: u64,
    /// time for mixing, in units of the engine
    pub work: u64,
    /// of the kind that programs use every day
    pub ordinary: bool,
}

/// Who asks. `process` is a number that the service gives to a connection's process, not its process id.
#[derive(Clone, Copy, Debug)]
pub struct Who<'a> {
    pub process: u64,
    /// at most `USER_BYTES`
    pub user: &'a [u8],
    pub weak: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Full {
    Count,
    Memory,
}

#[derive(Clone, Copy)]
pub struct Limit {
    pub count: u64,
    pub shared: u64,
    pub engine: u64,
}

/// One table for each kind of thing that is limited.
pub struct Shares {
    pub all: Limit,
    /// the part of `all` that only a user who has no more than `little` gets
    pub kept: Limit,
    pub little: Limit,
    pub user: Limit,
    pub process: Limit,
    pub weak_user: Limit,
    pub weak_process: Limit,
}

impl Limit {
    const fn without(self, less: Self) -> Self {
        Self {
            count: self.count.saturating_sub(less.count),
            shared: self.shared.saturating_sub(less.shared),
            engine: self.engine.saturating_sub(less.engine),
        }
    }
}

const MB: u64 = 1 << 20;

pub const STREAM_SHARES: Shares = Shares {
    all: Limit { count: STREAMS as u64, shared: 256 * MB, engine: 128 * MB },
    kept: Limit { count: 64, shared: 64 * MB, engine: 32 * MB },
    little: Limit { count: 16, shared: 16 * MB, engine: 8 * MB },
    user: Limit { count: 128, shared: 128 * MB, engine: 64 * MB },
    process: Limit { count: 64, shared: 128 * MB, engine: 32 * MB },
    weak_user: Limit { count: 64, shared: 48 * MB, engine: 24 * MB },
    weak_process: Limit { count: 16, shared: 48 * MB, engine: 24 * MB },
};

const fn only(count: u64) -> Limit {
    Limit { count, shared: 0, engine: 0 }
}

/// Percent of the mixing time.
const WORK_USER: u64 = 80;
const WORK_PROCESS: u64 = 60;
const WORK_WEAK_USER: u64 = 30;
/// So many programs of a weaker caller play one ordinary stream each, whatever the computer can do.
const WEAK_FIRST: usize = 8;

/// Requests that wait at the same time.
pub const REQUEST_SHARES: Shares = Shares {
    all: only(REQUESTS as u64),
    kept: only(32),
    little: only(4),
    user: only(32),
    process: only(8),
    weak_user: only(12),
    weak_process: only(4),
};

struct Entry {
    id: u64,
    process: u64,
    user: [u8; USER_BYTES],
    user_bytes: usize,
    weak: bool,
    uses: Use,
    /// the program had no other stream
    first: bool,
}

impl Entry {
    fn is_user(&self, user: &[u8]) -> bool {
        self.user.get(..self.user_bytes) == Some(user)
    }
}

pub struct Limits<const N: usize> {
    entries: [Option<Entry>; N],
    shares: &'static Shares,
}

impl<const N: usize> Limits<N> {
    pub const fn new(shares: &'static Shares) -> Self {
        Self { entries: [const { None }; N], shares }
    }

    /// Counts one more, or says what is full and changes nothing.
    pub fn take(&mut self, id: u64, who: Who, uses: Use) -> Result<(), Full> {
        let s = self.shares;
        self.fits(uses, s.all, |_| true)?;
        if self.fits(uses, s.little, |e| e.is_user(who.user)).is_err() {
            self.fits(uses, s.all.without(s.kept), |_| true)?;
        }
        self.fits(uses, s.user, |e| e.is_user(who.user))?;
        self.fits(uses, s.process, |e| e.process == who.process)?;
        if who.weak {
            self.fits(uses, s.weak_user, |e| e.weak && e.is_user(who.user))?;
            self.fits(uses, s.weak_process, |e| e.weak && e.process == who.process)?;
        }
        let mut user = [0; USER_BYTES];
        user.get_mut(..who.user.len()).ok_or(Full::Memory)?.copy_from_slice(who.user);
        let first = !self.entries.iter().flatten().any(|e| e.process == who.process);
        let place = self.entries.iter_mut().find(|e| e.is_none()).ok_or(Full::Count)?;
        *place = Some(Entry { id, process: who.process, user, user_bytes: who.user.len(), weak: who.weak, uses, first });
        Ok(())
    }

    /// Whether the mixing time for a counted entry is there, if the engine can do `all` units. Known only when the device is
    /// open. The first ordinary stream of a program always gets its time, for a weaker caller only in the first few programs
    /// of the user.
    pub fn work_fits(&self, id: u64, all: u64) -> bool {
        let Some(new) = self.entries.iter().flatten().find(|e| e.id == id) else { return false };
        let user = new.user.get(..new.user_bytes).unwrap_or_default();
        let weak_first = self.entries.iter().flatten().filter(|e| e.weak && e.first && e.is_user(user)).fold(0usize, |n, _| n.saturating_add(1));
        if new.first && new.uses.ordinary && (!new.weak || weak_first <= WEAK_FIRST) {
            return true;
        }
        let fits = |percent: u64, counts: &dyn Fn(&Entry) -> bool| {
            let sum = self.entries.iter().flatten().filter(|e| counts(e)).fold(0u64, |s, e| s.saturating_add(e.uses.work));
            sum.saturating_mul(100) <= all.saturating_mul(percent)
        };
        fits(100, &|_| true)
            && fits(WORK_USER, &|e| e.is_user(user))
            && fits(WORK_PROCESS, &|e| e.process == new.process)
            && (!new.weak || fits(WORK_WEAK_USER, &|e| e.weak && e.is_user(user)))
    }

    pub fn give_back(&mut self, id: u64) {
        for e in &mut self.entries {
            if e.as_ref().is_some_and(|e| e.id == id) {
                *e = None;
            }
        }
    }

    fn fits(&self, more: Use, limit: Limit, counts: impl Fn(&Entry) -> bool) -> Result<(), Full> {
        let (mut count, mut shared, mut engine) = (1u64, more.shared, more.engine);
        for e in self.entries.iter().flatten().filter(|e| counts(e)) {
            count = count.saturating_add(1);
            shared = shared.saturating_add(e.uses.shared);
            engine = engine.saturating_add(e.uses.engine);
        }
        if count > limit.count {
            Err(Full::Count)
        } else if shared > limit.shared || engine > limit.engine {
            Err(Full::Memory)
        } else {
            Ok(())
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn who(process: u64, user: &[u8], weak: bool) -> Who<'_> {
        Who { process, user, weak }
    }

    fn fill(l: &mut Limits<STREAMS>, first: u64, w: Who, uses: Use) -> (u64, Full) {
        let mut n = 0;
        loop {
            match l.take(first + n, w, uses) {
                Ok(()) => n += 1,
                Err(full) => return (n, full),
            }
        }
    }

    #[test]
    fn numbers() {
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        let small = Use { shared: 4096, engine: 4096, ..Use::default() };
        assert_eq!(fill(&mut l, 0, who(1, b"a", false), small), (64, Full::Count));
        assert_eq!(fill(&mut l, 100, who(2, b"a", false), small), (64, Full::Count));
        assert_eq!(fill(&mut l, 200, who(3, b"a", false), small), (0, Full::Count), "the user is full");
        assert_eq!(fill(&mut l, 300, who(4, b"b", false), small), (64, Full::Count), "another user is not");
        assert_eq!(fill(&mut l, 400, who(5, b"c", false), small), (16, Full::Count), "the rest is for users who have little");
        assert_eq!(fill(&mut l, 500, who(4, b"b", false), small), (0, Full::Count), "not for one who has much");
        for (n, user) in (6..).zip([b"d", b"e", b"f"]) {
            assert_eq!(fill(&mut l, n * 100, who(n, user, false), small), (16, Full::Count));
        }
        assert_eq!(fill(&mut l, 900, who(9, b"g", false), small), (0, Full::Count), "everything is full");
        l.give_back(7);
        assert_eq!(fill(&mut l, 950, who(9, b"g", false), small), (1, Full::Count));
        l.give_back(9999);
    }

    #[test]
    fn memory() {
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        let big = Use { shared: 16 * MB, engine: 0, ..Use::default() };
        assert_eq!(fill(&mut l, 0, who(1, b"a", false), big), (8, Full::Memory));
        assert_eq!(fill(&mut l, 10, who(2, b"b", false), big), (4, Full::Memory));
        assert_eq!(fill(&mut l, 20, who(3, b"c", false), big), (1, Full::Memory), "one is always little");
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        let work = Use { shared: 0, engine: 4 * MB, ..Use::default() };
        assert_eq!(fill(&mut l, 0, who(1, b"a", false), work), (8, Full::Memory));
        assert_eq!(fill(&mut l, 10, who(2, b"a", false), work), (8, Full::Memory));
        assert_eq!(fill(&mut l, 20, who(3, b"a", false), work), (0, Full::Memory));
        assert_eq!(l.take(99, who(9, b"z", false), Use { shared: 0, engine: u64::MAX, ..Use::default() }), Err(Full::Memory));
    }

    #[test]
    fn mixing_time() {
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        let mut id = 0;
        let mut fill = |l: &mut Limits<STREAMS>, w: Who, work, ordinary| {
            for n in 0.. {
                id += 1;
                l.take(id, w, Use { work, ordinary, ..Use::default() }).unwrap();
                if !l.work_fits(id, 1000) {
                    l.give_back(id);
                    return n;
                }
            }
            0
        };
        assert_eq!(fill(&mut l, who(1, b"a", true), 100, false), 3, "a weaker caller");
        assert_eq!(fill(&mut l, who(2, b"a", true), 100, false), 0, "all weaker callers of a user together");
        assert_eq!(fill(&mut l, who(3, b"a", false), 100, false), 5, "the user has 80 %");
        assert_eq!(fill(&mut l, who(4, b"b", false), 50, false), 4, "all together");
        assert_eq!(fill(&mut l, who(5, b"c", false), 10, true), 1, "the first ordinary stream of a program is never refused");
        assert_eq!(fill(&mut l, who(6, b"c", false), 10, false), 0);
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        assert_eq!(fill(&mut l, who(1, b"a", false), 100, false), 6, "one program");
        assert_eq!(fill(&mut l, who(1, b"a", false), u64::MAX, true), 0);
        assert!(!l.work_fits(9999, 1000), "nobody");
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        let mut programs = |l: &mut Limits<STREAMS>, from, weak| (from..from + 20).filter(|p| fill(l, who(*p, b"a", weak), 100, true) > 0).count();
        assert_eq!(programs(&mut l, 100, true), 8, "programs of a weaker caller");
        assert_eq!(programs(&mut l, 200, false), 20, "programs of the user itself");
    }

    #[test]
    fn a_few_users_do_not_shut_out_the_next_one() {
        let mut l = Limits::<REQUESTS>::new(&REQUEST_SHARES);
        let mut fill = |user: u8| (0..40u64).filter(|n| l.take(u64::from(user) * 100 + n, who(u64::from(user) * 10 + n / 8, &[user], false), Use::default()).is_ok()).count();
        assert_eq!([1, 2, 3, 4, 5].map(&mut fill), [32, 32, 32, 4, 4]);
        assert_eq!([6, 7, 8, 9, 10, 11, 12].map(&mut fill), [4, 4, 4, 4, 4, 4, 0]);
    }

    #[test]
    fn weak_callers_leave_room_for_the_user() {
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        let small = Use { shared: 4096, engine: 4096, ..Use::default() };
        let mut all = 0;
        for p in 0..10 {
            all += fill(&mut l, p * 100, who(p, b"a", true), small).0;
        }
        assert_eq!(all, 64);
        assert_eq!(fill(&mut l, 5000, who(50, b"a", false), small), (64, Full::Count));
        let mut l = Limits::<STREAMS>::new(&STREAM_SHARES);
        assert_eq!(fill(&mut l, 0, who(1, b"a", true), Use { shared: 16 * MB, engine: 0, ..Use::default() }), (3, Full::Memory));
        assert_eq!(fill(&mut l, 10, who(2, b"a", true), Use { shared: 0, engine: 8 * MB, ..Use::default() }), (3, Full::Memory));
    }
}
