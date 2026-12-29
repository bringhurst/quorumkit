//! Can Alice send the correction for file 1042 to group 9?
use quorumkit::sharding::{Error, Range, Ring, Row};

fn main() -> Result<(), Error> {
    let rows = [
        Row {
            range: Range::new(0, 1042),
            group: 5,
            generation: 1,
        },
        Row {
            range: Range::new(1042, 1046),
            group: 7,
            generation: 2,
        },
        Row {
            range: Range::new(1046, 0),
            group: 9,
            generation: 2,
        },
    ];

    // The cache has only the last row. Fetch the map on a miss.
    let cache = Ring::cache(&rows[2..])?;
    match cache.lookup(1042) {
        None => println!("Cache miss"),
        Some(_) => println!("Cache hit"),
    }

    let map = Ring::complete(&rows)?;
    let owner = map.lookup(1042).expect("a complete map covers every key");
    println!("File 1042: group {}", owner.group);

    for hit in map.overlaps(Range::new(1042, 1047)) {
        println!("Contact group {}", hit.group);
    }
    Ok(())
}
