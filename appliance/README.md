# Track B, B2 — keypair generation & distribution appliance

Not built yet, and out of scope for this codebase scaffold — this track is
physical hardware bring-up (ST33 / S3FV9RR / Optiga Trust M secure elements,
host MCU firmware) per `master_plan_1.md` §7.11/§7.11a and the BOM in §8.
It has its own build order (bring-up → applet dev → PIN integration →
custody flow → export paths → secure boot → provisioning tooling →
enclosure) starting with ordering eval kits — nothing to scaffold in a repo
until hardware is in hand.
