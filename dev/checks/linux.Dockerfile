# The Linux edition's build and check image: what the CI Linux job installs, plus what --check (SSH server and
# gnome-keyring) and the DB-backed --startup-check (Xvfb, D-Bus) need. Servers are seeded through their own containers,
# so no database clients are installed here.
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        cmake g++ make pkg-config ca-certificates ccache \
        libgtk-4-dev libadwaita-1-dev libpq-dev libsecret-1-dev libjson-glib-dev libmongoc-dev libhiredis-dev \
        libsqlite3-dev sqlite3 libmysqlclient-dev libcurl4-openssl-dev libuv1-dev libssl-dev zlib1g-dev glib-networking \
        openssh-client openssh-server gnome-keyring dbus-x11 xvfb xauth \
    && rm -rf /var/lib/apt/lists/*
