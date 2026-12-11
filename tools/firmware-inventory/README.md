# Offline inventory

Run `python3 tools/firmware-inventory/inventory.py /path/to/offline-copy` in the project directory. Supply a stable directory on a host filesystem. Keep proprietary samples outside Git. Redirect the JSON to a different directory under ignored `artifacts/` if needed. Do not place the output inside the input directory.

The inventory visits regular files, skips links and Windows reparse points, streams SHA-256 over each file and reports length plus coarse header information. For ELF headers it records class and numeric machine ID. It neither unpacks containers nor authenticates signatures. Inspect file names before sharing an inventory.

At M2, record acquisition provenance, board coverage, component versions and independently published digests separately from these local hashes. An archive containing multiple boards needs a documented selection for RFT81UW.
