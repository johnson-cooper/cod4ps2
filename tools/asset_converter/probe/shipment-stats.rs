// Probe for CoD4PS2 Milestone 2 (scratch; GPL-3.0-only, uses the cod4-decomp asset reader).
use assets::zone::{Asset, KeepAll, Zone};
use std::collections::BTreeMap;
use std::fs::File;
use std::path::PathBuf;

fn main() {
    let name = std::env::args().nth(1).unwrap_or("mp_shipment".into());
    let root = PathBuf::from(std::env::var_os("COD4_PATH").expect("COD4_PATH"));
    let path = root.join("zone/english").join(format!("{name}.ff"));
    let zone = Zone::open(std::io::BufReader::new(File::open(&path).unwrap())).unwrap();
    zone.decode(&KeepAll, |a| match a {
        Asset::Clipmap(c) => {
            println!("CLIPMAP {}: planes {} brushes {} brush_sides {} nodes {} leafs {} cmodels {} tri_verts {} tris {} partitions {} aabb_trees {} static_models {} vis {}B clusters {}",
                c.name.as_deref().unwrap_or("?"), c.planes.len(), c.brushes.len(), c.brush_sides.len(), c.nodes.len(), c.leafs.len(), c.cmodels.len(),
                c.verts.len(), c.tri_indices.len() / 3, c.partitions.len(), c.aabb_trees.len(), c.static_models.len(), c.visibility.len(), c.num_clusters);
            if let Some(me) = &c.map_ents { println!("  map_ents: {} B", format!("{me:?}").len()); }
        }
        Asset::GfxWorld(w) => {
            let d = &w.dpvs;
            println!("GFXWORLD {}: bounds {:?}..{:?}", w.name.as_deref().unwrap_or("?"), w.mins, w.maxs);
            println!("  surfaces {} (static {}) vertices {} (raw {} B) indices {} (tris {}) lightmaps {} cells {} smodels {} portals {} cull_groups {}",
                d.surfaces.len(), d.static_surface_count, w.vertex_count, w.vertices.len(), w.indices.len(), w.indices.len() / 3,
                w.lightmaps.len(), w.cells.len(), d.smodel_count, w.cells.iter().map(|c| c.portals.len()).sum::<usize>(), d.cull_groups.len());
            let mut mats: BTreeMap<String, (usize, usize)> = BTreeMap::new();
            for s in &d.surfaces {
                let n = s.material.as_ref().map(|m| m.name.as_deref().unwrap_or("?").to_string()).unwrap_or("<none>".into());
                let e = mats.entry(n).or_default(); e.0 += 1; e.1 += s.tri_count as usize;
            }
            println!("  distinct surface materials {}", mats.len());
            let mut v: Vec<_> = mats.iter().collect(); v.sort_by_key(|(_, (_, t))| std::cmp::Reverse(*t));
            for (n, (s, t)) in v.iter().take(12) { println!("    {n}: {s} surfaces, {t} tris"); }
        }
        Asset::XModel(_) => {}
        Asset::Image(i) => { println!("IMAGE {} {}x{}", i.name.as_deref().unwrap_or("?"), i.width, i.height); }
        _ => {}
    }).unwrap();
}
