//! cargo run --example fetch -- <url or path> <discard> <out.j2c|out.jph>
fn main() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 4 {
        eprintln!("usage: {} <url or path> <discard> <out.j2c|out.jph>", args[0]);
        std::process::exit(2);
    }
    let mut options = j2k_fetch::Options::discard(args[2].parse()?);
    if args[3].ends_with(".jph") {
        options.format = j2k_fetch::Format::Jph;
    }
    let image = j2k_fetch::fetch(&args[1], &options)?;
    std::fs::write(&args[3], &image.data)?;
    println!(
        "{}x{} ({}, {} layers, {} -> {} levels): read {} of {} bytes in {} requests ({}), wrote {} bytes",
        image.width, image.height, image.progression, image.layers, image.levels_before, image.levels_after,
        image.bytes_read, image.source_size, image.requests, image.strategy, image.data.len()
    );
    Ok(())
}
