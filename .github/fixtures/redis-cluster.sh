#!/bin/sh
# A one-node Redis Cluster for the Cluster view (README, Redis cluster). Start the node first, for example
#   redis-server --port 37001 --cluster-enabled yes --cluster-config-file nodes-37001.conf \
#     --cluster-announce-ip 127.0.0.1 --requirepass cowboy-redis-fixture-root --save '' --appendonly no
# then run this script: the node takes all 16,384 slots, the reader account is created, and three keys are added.
set -eu

export REDISCLI_AUTH=cowboy-redis-fixture-root
client() { redis-cli -h 127.0.0.1 -p "${DBCOWBOY_FIXTURE_REDIS_CLUSTER_PORT:-37001}" "$@"; }
client CLUSTER ADDSLOTSRANGE 0 16383 >/dev/null
tries=0
until client CLUSTER INFO | grep -q 'cluster_state:ok'; do
  tries=$((tries + 1))
  if [ "$tries" -gt 30 ]; then echo "The Redis Cluster fixture node didn't reach cluster_state:ok." >&2; exit 1; fi
  sleep 1
done
client ACL SETUSER cowboy_reader reset on '>cowboy-redis-fixture' '~*' resetchannels \
  '+@read' '+ping' '+echo' '+info' '+client|setname' '+client|setinfo' '+client|list' \
  '+cluster|info' '+cluster|shards' '+cluster|nodes' '+cluster|myid' '+cluster|keyslot' '+cluster|countkeysinslot' \
  '+command|list' '+command|info' '+command|docs' '+command|count' >/dev/null
# Two keys sharing the {cargo} hash tag (so the same slot) and one without.
client SET '{cargo}:north' 'crate north' >/dev/null
client SET '{cargo}:east' 'crate east' >/dev/null
client SET depot 'Salt Lake City' >/dev/null
# Reviewed edits: the writer, which may write only keys under edits:*. The edit checks add their keys and remove them.
client ACL SETUSER cowboy_writer reset on '>cowboy-redis-writer' '~edits:*' resetchannels \
  '+@read' '+@write' '+@transaction' '-@dangerous' '+ping' '+echo' '+info' '+client|setname' '+client|setinfo' \
  '+cluster|info' '+cluster|shards' '+cluster|nodes' '+cluster|myid' '+cluster|keyslot' >/dev/null
