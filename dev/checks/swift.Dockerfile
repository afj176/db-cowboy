# Swift on Linux for the macOS edition's Foundation harnesses (mac/tests/foundation): they compile the data-layer
# sources without SwiftUI and run them against the local servers. The CQL harness links the Cassandra driver that the
# Linux build compiles (libcassandra_static.a), so no driver is installed here.
FROM swift:6.3-noble
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        pkg-config libmysqlclient-dev libmongoc-dev libpq-dev sqlite3 libsqlite3-dev libuv1-dev libssl-dev zlib1g-dev \
        python3 \
    && rm -rf /var/lib/apt/lists/*
