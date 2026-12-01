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

# The slow log and latency, streams, Pub/Sub, console and cluster views read with admin and connection commands
# outside @read; the reader may run these reads only. allchannels lets it subscribe (it may not publish).
client ACL SETUSER cowboy_reader '+slowlog|get' '+slowlog|len' '+latency|latest' '+latency|history' '+latency|doctor' \
  '+command|list' '+command|info' '+command|docs' '+command|count' \
  '+pubsub|channels' '+pubsub|numsub' '+pubsub|numpat' '+pubsub|shardchannels' '+subscribe' '+psubscribe' '+unsubscribe' '+punsubscribe' \
  '+cluster|info' '+cluster|shards' '+cluster|nodes' '+cluster|myid' '+cluster|keyslot' '+cluster|countkeysinslot' allchannels >/dev/null
# A publisher the checks use to send Pub/Sub messages to the reader's live view; it may only publish to cowboy:*.
client ACL SETUSER cowboy_publisher reset on '>cowboy-redis-fixture-publisher' resetchannels '&cowboy:*' '+publish' '+ping' >/dev/null
# Latency events and slow log entries: two busy scripts (40 and 30 million loop turns, roughly 50 to 100 ms and 40 to
# 75 ms), a second apart, over a 20 ms threshold. TIME is frozen inside a script, so the loops count turns instead.
client CONFIG SET latency-monitor-threshold 20 >/dev/null
client EVAL "for i = 1, 40000000 do local x = i * 2 end return 1" 0 >/dev/null
sleep 1.1
client EVAL "for i = 1, 30000000 do local x = i * 2 end return 2" 0 >/dev/null
# A stream with two consumer groups: shippers has read three entries (alice holds two unacknowledged, bob acknowledged
# his one), audit has read nothing, so its lag is all five.
client -n 3 XADD stream:orders 1-1 item crate-1 >/dev/null
client -n 3 XADD stream:orders 1-2 item crate-2 >/dev/null
client -n 3 XADD stream:orders 1-3 item crate-3 >/dev/null
client -n 3 XADD stream:orders 1-4 item crate-4 >/dev/null
client -n 3 XADD stream:orders 1-5 item crate-5 >/dev/null
client -n 3 XGROUP CREATE stream:orders shippers 0 >/dev/null
client -n 3 XGROUP CREATE stream:orders audit 0 >/dev/null
client -n 3 XREADGROUP GROUP shippers alice COUNT 2 STREAMS stream:orders '>' >/dev/null
client -n 3 XREADGROUP GROUP shippers bob COUNT 1 STREAMS stream:orders '>' >/dev/null
client -n 3 XACK stream:orders shippers 1-3 >/dev/null
# Key shapes: a sorted set of 40 scores, a geo set of three depots, a HyperLogLog and a bitmap.
index=1
while [ "$index" -le 40 ]; do
  echo "ZADD shape:scores $((index * index % 97)) member-$index"
  index=$((index + 1))
done | client -n 3 --pipe >/dev/null
client -n 3 GEOADD shape:depots -111.891 40.7608 'Salt Lake City' -116.2023 43.615 Boise -122.6765 45.5231 Portland >/dev/null
client -n 3 PFADD shape:visitors ada bo cy dee >/dev/null
for bit in 1 3 4 10; do client -n 3 SETBIT shape:active "$bit" 1 >/dev/null; done
# Reviewed edits (README, Redis): a writer that may write only keys under edits:*, and a key of each type in database 3
# for it to edit. The edit checks put these keys back as they are here before they start.
client ACL SETUSER cowboy_writer reset on '>cowboy-redis-writer' '~edits:*' resetchannels \
  '+@read' '+@write' '+@transaction' '-@dangerous' '+ping' '+echo' '+select' '+info' '+client|setname' '+client|setinfo' >/dev/null
client -n 3 SET edits:string 'first draft' >/dev/null
client -n 3 HSET edits:hash state received destination Boise >/dev/null
client -n 3 RPUSH edits:list Portland Boise Ogden >/dev/null
client -n 3 SADD edits:set cold dry >/dev/null
client -n 3 ZADD edits:zset 1 normal 2 rush >/dev/null
client -n 3 XADD edits:stream 1-1 state received >/dev/null
client -n 3 SET edits:expiring soon EX 86400 >/dev/null
if client COMMAND INFO JSON.SET | grep -qi 'json.set'; then
  client -n 3 JSON.SET edits:json '$' '{"name":"Durango","route":{"from":"Boise"},"stops":[1,2]}' >/dev/null
fi
