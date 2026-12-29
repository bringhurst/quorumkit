//! Time the same file lookups as benchmarks/sharding.cpp.
use quorumkit::sharding::{Error, Range, Ring, Row};
use std::time::Instant;

fn measure(count: u64) -> Result<(), Error> {
    let mut rows = Vec::new();
    for i in 0..count {
        rows.push(Row {
            range: Range::partition(count.into(), i)?,
            group: i + 1,
            generation: 1,
        });
    }
    let ring = Ring::complete(&rows)?;

    // An odd stride visits every slot once. The top 16 bits give the slot.
    let mut queries = Vec::new();
    for i in 0..65536_u64 {
        let slot = (i * 40503) % 65536;
        queries.push(((slot << 48) | i, 1 + slot / (65536 / count)));
    }

    // Warm up the index before collecting five wall clock samples.
    for pass in 0..7 {
        let start = Instant::now();
        for &(key, group) in &queries {
            assert_eq!(ring.lookup(key).unwrap().group, group);
        }

        let ns = start.elapsed().as_nanos() as f64 / queries.len() as f64;
        if pass >= 2 {
            println!("Rust {count} {ns:.2} ns/lookup");
        }
    }
    Ok(())
}

fn main() -> Result<(), Error> {
    for count in [16, 256, 65536] {
        measure(count)?;
    }
    Ok(())
}
