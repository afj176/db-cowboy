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
