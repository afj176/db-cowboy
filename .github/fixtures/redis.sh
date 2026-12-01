#!/bin/sh
set -eu

export REDISCLI_AUTH=cowboy-redis-fixture-root
client() { redis-cli -h 127.0.0.1 -p "${DBCOWBOY_FIXTURE_REDIS_PORT:-6379}" "$@"; }
client ACL SETUSER cowboy_reader reset on '>cowboy-redis-fixture' '~*' \
  '+@read' '+ping' '+echo' '+select' '+info' '+client|setname' '+client|setinfo' '+client|list'
client -n 3 HSET shipment:2048 state received destination 'Salt Lake City' empty ''
printf '\377\000\011' | client -n 3 -x HSET shipment:2048 binary
client -n 3 PEXPIRE shipment:2048 3600000
client -n 3 SET shipment:summary '54 pending'
printf 'shipment:bin\000key' | client -n 3 -x COPY shipment:summary
client -n 3 RPUSH shipment:stops Portland Boise
client -n 3 SADD shipment:tags delayed cold
client -n 3 ZADD shipment:priority 2 rush 1 normal
client -n 3 XADD shipment:events '*' state received
printf 'binary\000key' | client -n 3 -x SADD shipment:tags
client -n 0 SET unrelated 'outside selected database'
index=0
while [ "$index" -lt 280 ]; do
  echo "SET scan:$index proof"
  index=$((index + 1))
done | client -n 3 --pipe

client -n 3 XADD page:stream 1-1 state step-1 f02 a f03 b f04 c f05 d f06 e f07 f f08 g f09 omitted
index=1
while [ "$index" -le 205 ]; do
  printf 'RPUSH page:list cargo-%s\nZADD page:zset %s cargo-%s\n' "$index" "$index" "$index"
  if [ "$index" -gt 1 ]; then printf 'XADD page:stream 1-%s state step-%s\n' "$index" "$index"; fi
  index=$((index + 1))
done | client -n 3 --pipe

# Module keys for the Modules view and the inspector, when the server has the modules (Redis 8 ships them built in;
# a server without them skips this, and the checks expect no modules).
# The Modules view lists Search indexes; a server without the Search module has no such commands to allow.
if client COMMAND INFO FT._LIST | grep -qi 'ft._list'; then
  client ACL SETUSER cowboy_reader '+ft._list' '+ft.info' >/dev/null
fi
if client -n 3 JSON.SET module:json '$' '{"name":"Durango","stops":[1,2],"cold":true,"route":{"from":"Boise"}}' 2>/dev/null | grep -q OK; then
  client -n 3 TS.CREATE module:temps RETENTION 0 LABELS sensor cold >/dev/null
  client -n 3 TS.ADD module:temps 1700000000000 3.5 >/dev/null
  client -n 3 TS.ADD module:temps 1700000060000 4.25 >/dev/null
  client -n 3 BF.ADD module:seen cargo-1 >/dev/null
  # Search indexes only cover database 0; FT._LIST shows them from any database.
  client -n 0 JSON.SET module:indexed '$' '{"name":"Boise"}' >/dev/null
  client -n 0 FT.CREATE module_index ON JSON PREFIX 1 module: SCHEMA '$.name' AS name TEXT >/dev/null
  # Search with vectors: three hashes with FLOAT32 embeddings (north [1,0,0], east [0,1,0], northeast [0.7071,0.7071,0]).
  client ACL SETUSER cowboy_reader '+ft.search' >/dev/null
  # The index comes first, so each hash is indexed as it's written.
  client -n 0 FT.CREATE cargo_index ON HASH PREFIX 1 cargo: SCHEMA title TEXT kind TAG \
    embedding VECTOR FLAT 6 TYPE FLOAT32 DIM 3 DISTANCE_METRIC COSINE >/dev/null
  client -n 0 HSET cargo:north title 'cold crate north' kind cold >/dev/null
  printf '\000\000\200\077\000\000\000\000\000\000\000\000' | client -n 0 -x HSET cargo:north embedding >/dev/null
  client -n 0 HSET cargo:east title 'dry crate east' kind dry >/dev/null
  printf '\000\000\000\000\000\000\200\077\000\000\000\000' | client -n 0 -x HSET cargo:east embedding >/dev/null
  client -n 0 HSET cargo:northeast title 'cold pallet northeast' kind cold >/dev/null
  printf '\363\004\065\077\363\004\065\077\000\000\000\000' | client -n 0 -x HSET cargo:northeast embedding >/dev/null
fi
# A vector set for the Search view, when the server has them (Redis 8). Vector set commands aren't in @read.
if client COMMAND INFO VADD | grep -qi 'vadd'; then
  client ACL SETUSER cowboy_reader '+vsim' '+vcard' '+vdim' '+vinfo' '+vgetattr' >/dev/null
  client -n 3 VADD vectors:cargo VALUES 3 1 0 0 north SETATTR '{"kind":"cold"}' >/dev/null
  client -n 3 VADD vectors:cargo VALUES 3 0 1 0 east >/dev/null
  client -n 3 VADD vectors:cargo VALUES 3 0.7071 0.7071 0 northeast >/dev/null
fi
