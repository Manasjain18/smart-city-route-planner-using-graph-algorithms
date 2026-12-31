#!/usr/bin/env python3
"""Cut an OpenStreetMap extract down to the ten road classes this project routes
on, keeping the points they use and the turn restrictions between them.

Used to give another router the same roads, for comparison.

usage: python filter_main_roads.py IN.osm.pbf OUT.osm.pbf
"""
import sys

import osmium

CLASSES = {"motorway", "trunk", "primary", "secondary", "tertiary"}
CLASSES |= {name + "_link" for name in CLASSES}


def main():
    source, target = sys.argv[1], sys.argv[2]
    roads = (osmium.FileProcessor(source, osmium.osm.WAY | osmium.osm.RELATION)
             .with_filter(osmium.filter.KeyFilter("highway", "restriction")))
    # The writer collects the referenced points from the source when it closes.
    with osmium.BackReferenceWriter(target, ref_src=source, overwrite=True) as writer:
        for entry in roads:
            if entry.is_way():
                if entry.tags.get("highway") in CLASSES:
                    writer.add_way(entry)
            elif entry.tags.get("type") == "restriction":
                writer.add_relation(entry)


if __name__ == "__main__":
    main()
