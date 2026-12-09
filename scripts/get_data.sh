#!/usr/bin/env bash
# Download, decompress and verify the NASDAQ ITCH 5.0 file for 2019-01-30 (SPEC §2.2).
# Idempotent: if the raw file already has the right size and the manifest exists, it does nothing.
# Integrity: NASDAQ's .md5sum link is 404, so we rely on the gzip CRC32/ISIZE check (pigz exits non-zero on a
# mismatch), the exact raw size, the sha256 recorded in the manifest, and the published message counts (M1).
set -euo pipefail
cd "$(dirname "$0")/.."

URL="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz"
GZ=data/01302019.NASDAQ_ITCH50.gz
RAW=data/01302019.NASDAQ_ITCH50
GZ_BYTES=4764426091
RAW_BYTES=11245883092
MANIFEST=results/data_manifest.json

mkdir -p data results
size() { stat -c %s "$1" 2>/dev/null || echo 0; }

if [[ $(size "$RAW") == "$RAW_BYTES" && -f "$MANIFEST" ]]; then
  echo "already have $RAW ($RAW_BYTES bytes) and $MANIFEST"; exit 0
fi

if [[ $(size "$RAW") != "$RAW_BYTES" ]]; then
  if [[ $(size "$GZ") != "$GZ_BYTES" ]]; then
    # -C - resumes a partial download (the server sends Accept-Ranges: bytes).
    curl -fL -C - --retry 5 --retry-delay 30 -o "$GZ" "$URL"
  fi
  [[ $(size "$GZ") == "$GZ_BYTES" ]] || { echo "gz size $(size "$GZ") != $GZ_BYTES"; exit 1; }
  # Decompress to a temp name so a crash never leaves a half file under the final name.
  pigz -dc "$GZ" > "$RAW.part"
  mv "$RAW.part" "$RAW"
fi
[[ $(size "$RAW") == "$RAW_BYTES" ]] || { echo "raw size $(size "$RAW") != $RAW_BYTES"; exit 1; }

SHA=$(sha256sum "$RAW" | cut -d' ' -f1)
cat > "$MANIFEST" <<JSON
{
  "url": "$URL",
  "prepared_utc": "$(date -u +%Y-%m-%dT%H:%M:%SZ)",
  "gz_bytes": $GZ_BYTES,
  "gz_check": "pigz -dc exit 0 (gzip CRC32 + ISIZE verified)",
  "raw_file": "$RAW",
  "raw_bytes": $RAW_BYTES,
  "raw_sha256": "$SHA"
}
JSON
rm -f "$GZ"
echo "ok: $RAW $RAW_BYTES bytes, sha256 $SHA, gz deleted"
