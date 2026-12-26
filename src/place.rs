//! Where code goes, by how often it ran in the training races: what runs together stands together, so more of it fits in the
//! processor's caches. A function's steps so that the usual way goes straight on; functions next to those that call them the
//! most, by the clusters of Ottoni and Maher ("Optimizing Function Placement for Large-Scale Data-Center Applications").

use std::collections::BTreeMap;

use crate::native::{Piece, Step};

/// What ran less than this in four Grands Prix, some 100,000 pictures, counts as never; and in a function that's called often,
/// what ran in less than one of so many calls.
const SELDOM: u64 = 500;
const CALLS: u64 = 50;
/// Bytes that functions are gathered in, and how much thinner a cluster may get by it.
const CLUSTER: usize = 64 << 10;
const THINNER: u64 = 8;

/// The runs of steps in the order they are written, and how many of them are for the part that runs often.
pub fn place(steps: &[Step]) -> (Vec<(usize, usize)>, usize) {
    let n = steps.len();
    if steps.iter().all(|s| s.count < SELDOM) { return (vec![(0, n)], 1); }
    let mut into = vec![0u32; n + 1];                               // ways that lead to each
    let mut first = vec![false; n + 1];
    first[0] = true;
    into[0] = 2;
    for (i, s) in steps.iter().enumerate() {
        for &to in s.to() { first[to] = true; into[to] += 1; }
        if !s.to().is_empty() || !s.falls() { first[i + 1] = true; }
        if s.falls() { into[i + 1] += 1; }
    }
    let starts: Vec<usize> = (0..n).filter(|&i| first[i]).collect();
    let block = |step: usize| starts.partition_point(|&s| s <= step) - 1;
    let end = |b: usize| starts.get(b + 1).copied().unwrap_or(n);
    let count = |b: usize| steps[starts[b]].count;
    let hot = |b: usize| b == 0 || count(b) >= SELDOM.max(count(0) / CALLS) && into[starts[b]] > 0;
    let mut edges: Vec<(u64, bool, usize, usize)> = Vec::new();
    for b in (0..starts.len()).filter(|&b| hot(b)) {
        let last = &steps[end(b) - 1];
        let next = (last.falls() && end(b) < n).then(|| b + 1);
        let c = steps[end(b) - 1].count;
        let to = if let crate::native::Do::Jump(to) = last.what { Some(block(to)) } else { None };
        let alone = |b: usize| into[starts[b]] == 1;
        let (jumps, falls) = match (to, next) {
            (Some(t), Some(f)) => if alone(t) { (count(t).min(c), c.saturating_sub(count(t))) } else if alone(f) { (c.saturating_sub(count(f)), count(f).min(c)) } else { (count(t).min(c), count(f).min(c)) },
            _ => (c, c),
        };
        if let Some(t) = to { if hot(t) { edges.push((jumps, false, b, t)); } }
        if let Some(f) = next { if hot(f) { edges.push((falls, true, b, f)); } }
    }
    edges.sort_by_key(|&(w, falls, b, _)| (std::cmp::Reverse(w), !falls, b));
    let mut chain: Vec<usize> = (0..starts.len()).collect();
    let mut chains: Vec<Vec<usize>> = (0..starts.len()).map(|b| if hot(b) { vec![b] } else { vec![] }).collect();
    for (_, _, a, b) in edges {
        let (x, y) = (chain[a], chain[b]);
        if x == y || b == 0 || chains[x].last() != Some(&a) || chains[y][0] != b { continue; }
        let more = std::mem::take(&mut chains[y]);
        for &m in &more { chain[m] = x; }
        chains[x].extend(more);
    }
    chains.retain(|c| !c.is_empty());
    // As they were, but those that run much less than the function is called behind the others.
    let seldom = |c: &[usize]| c[0] != 0 && c.iter().all(|&b| count(b) < count(0) / 8);
    chains.sort_by_key(|c| (seldom(c), c[0]));
    let mut runs: Vec<(usize, usize)> = Vec::new();
    let add = |runs: &mut Vec<(usize, usize)>, from: usize, b: usize| match runs[from..].last_mut() { Some(r) if r.1 == starts[b] => r.1 = end(b), _ => runs.push((starts[b], end(b))) };
    for &b in chains.iter().flatten() { add(&mut runs, 0, b); }
    let often = runs.len();
    for b in (0..starts.len()).filter(|&b| !hot(b)) { add(&mut runs, often, b); }
    (runs, often)
}

/// The functions that ran, in the order their first parts go. `links`: who calls whom, and how often.
pub fn functions(pieces: &[Piece], links: &[(u32, u32, u64)]) -> Vec<usize> {
    let at: BTreeMap<u32, usize> = pieces.iter().enumerate().filter(|(_, p)| p.count >= SELDOM).map(|(i, p)| (p.address, i)).collect();
    // The one that calls it the most.
    let mut calls: BTreeMap<(u32, u32), u64> = BTreeMap::new();
    for &(from, to, n) in links { if from != to { *calls.entry((to, from)).or_default() += n; } }
    let mut best: BTreeMap<u32, (u64, u32)> = BTreeMap::new();
    for (&(to, from), &n) in &calls { let b = best.entry(to).or_default(); if n > b.0 { *b = (n, from); } }
    struct Cluster { functions: Vec<usize>, size: usize, heat: u64 }
    let size = |i: usize| (pieces[i].split - pieces[i].begin) * 4 + 1;
    let mut clusters: BTreeMap<usize, Cluster> = at.values().map(|&i| (i, Cluster { functions: vec![i], size: size(i), heat: pieces[i].count * size(i) as u64 })).collect();
    let mut within: BTreeMap<usize, usize> = at.values().map(|&i| (i, i)).collect();
    let mut order: Vec<usize> = at.values().copied().collect();
    order.sort_by_key(|&i| (std::cmp::Reverse(pieces[i].count), i));
    for i in order {
        let Some(&(n, from)) = best.get(&pieces[i].address) else { continue };
        let Some(&caller) = at.get(&from) else { continue };
        let (a, b) = (within[&caller], within[&i]);
        // Not to one of many callers.
        if a == b || n < pieces[i].count / 10 { continue; }
        let (x, y) = (&clusters[&a], &clusters[&b]);
        if x.size + y.size > CLUSTER || (x.heat + y.heat) / (x.size + y.size) as u64 * THINNER < x.heat / x.size as u64 { continue; }
        let y = clusters.remove(&b).unwrap();
        for &f in &y.functions { within.insert(f, a); }
        let x = clusters.get_mut(&a).unwrap();
        x.functions.extend(y.functions);
        x.size += y.size;
        x.heat += y.heat;
    }
    let mut clusters: Vec<Cluster> = clusters.into_values().collect();
    clusters.sort_by_key(|c| (std::cmp::Reverse(c.heat / c.size as u64), c.functions[0]));
    clusters.into_iter().flat_map(|c| c.functions).collect()
}
