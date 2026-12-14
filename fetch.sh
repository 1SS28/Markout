#!/bin/sh
# downloads nasdaq's public totalview-itch 5.0 sample for 2019-07-30 (3.66 GB) into data/.
# the server is slow per connection, so it pulls byte ranges in parallel and resumes each one
set -eu
url="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/07302019.NASDAQ_ITCH50.gz"
size=3662140094
out=data/07302019.NASDAQ_ITCH50.gz
parts=${PARTS:-12}

cd "$(dirname "$0")"
mkdir -p data
if [ -f "$out" ] && [ $(($(wc -c < "$out"))) -eq $size ]; then echo "$out is already here"; exit 0; fi

part() {  # index, first byte, last byte
    f="$out.part$1"
    want=$(($3 - $2 + 1))
    tries=0
    while :; do
        have=0
        [ -f "$f" ] && have=$(($(wc -c < "$f")))
        [ $have -ge $want ] && return 0
        tries=$((tries + 1))
        [ $tries -gt 30 ] && { echo "part $1 failed" >&2; return 1; }
        curl -sfL --max-time 1800 -r $(($2 + have))-$3 "$url" >> "$f" || sleep 3
    done
}

step=$(((size + parts - 1) / parts))
i=0
while [ $i -lt $parts ]; do
    lo=$((i * step))
    hi=$((lo + step - 1))
    [ $hi -ge $size ] && hi=$((size - 1))
    part $i $lo $hi &
    i=$((i + 1))
done
wait

i=0
: > "$out.tmp"
while [ $i -lt $parts ]; do cat "$out.part$i" >> "$out.tmp"; i=$((i + 1)); done
[ $(($(wc -c < "$out.tmp"))) -eq $size ] || { echo "size mismatch, rerun to resume" >&2; exit 1; }
gzip -t "$out.tmp"
mv "$out.tmp" "$out"
rm -f "$out".part*
echo "$out ok"
