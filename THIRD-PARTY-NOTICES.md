# Third-party components

- .NET 10 runtime: Microsoft, MIT license. https://github.com/dotnet/runtime/blob/main/LICENSE.TXT
- Windows App SDK (WinUI, Foundation, InteractiveExperiences, DWrite components): Microsoft, MIT license and component-specific notices included in the NuGet distribution. https://github.com/microsoft/WindowsAppSDK/blob/main/LICENSE
- Npgsql 10.0.3: PostgreSQL License. https://github.com/npgsql/npgsql/blob/main/LICENSE
- MongoDB.Driver and MongoDB.Bson 3.14.1: MongoDB, Apache-2.0. https://www.nuget.org/packages/MongoDB.Driver/3.14.1
- StackExchange.Redis 3.4.35: Stack Exchange, MIT. https://github.com/StackExchange/StackExchange.Redis
- Microsoft.Data.Sqlite 10.0.15: Microsoft, MIT. SQLitePCLRaw 2.1.13: Apache-2.0. SQLite is in the public domain. https://github.com/dotnet/efcore and https://github.com/ericsink/SQLitePCL.raw and https://sqlite.org/copyright.html
- MySqlConnector 2.6.2: Bradley Grainger, MIT. https://github.com/mysql-net/MySqlConnector
- CassandraCSharpDriver 3.23.0: DataStax, Apache-2.0. https://www.nuget.org/packages/CassandraCSharpDriver/3.23.0
- DnsClient 1.6.1: Apache-2.0. https://www.nuget.org/packages/DnsClient/1.6.1
- SharpCompress 0.48.1 and ZstdSharp.Port 0.7.3: MIT. https://www.nuget.org/packages/SharpCompress/0.48.1 and https://www.nuget.org/packages/ZstdSharp.Port/0.7.3
- Snappier 1.3.1: BSD-3-Clause. https://www.nuget.org/packages/Snappier/1.3.1
- Microsoft.Extensions.Logging.Abstractions and Microsoft.Extensions.DependencyInjection.Abstractions 10.0.0 (used by Npgsql): Microsoft .NET, MIT.
- System.Security.Cryptography.ProtectedData: Microsoft .NET, MIT.
- SSH.NET 2026.0.1 (SSH tunnels): MIT license. https://github.com/sshnet/SSH.NET/blob/develop/LICENSE
- BouncyCastle.Cryptography 2.7.0 (used by SSH.NET): MIT license. https://github.com/bcgit/bc-csharp/blob/master/LICENSE.md
- Windows system fonts are referenced from Windows and are not redistributed.
- Libadwaita is used on Linux through the system package. License LGPL-2.1-or-later. https://gitlab.gnome.org/GNOME/libadwaita
- libpq is bundled on macOS and provided by the Linux system package. The macOS application includes the PostgreSQL copyright notice. https://www.postgresql.org/about/licence/
- MongoDB C Driver and libbson are bundled on macOS and provided by system packages on Linux. Apache-2.0 and component-specific notices. https://github.com/mongodb/mongo-c-driver
- Hiredis is provided through the Linux system package. BSD-3-Clause. https://github.com/redis/hiredis
- libmysqlclient is bundled on macOS from Homebrew and provided by the Ubuntu system package on Linux. GPL-2.0-only with the Universal FOSS Exception. https://github.com/mysql/mysql-server and https://formulae.brew.sh/formula/mysql-client%408.4
- libcurl is provided through the Linux system package. curl license. https://curl.se/docs/copyright.html
- The Apache Cassandra C/C++ driver is bundled on macOS and Linux. Apache-2.0, with third-party notices in the upstream license file. https://github.com/apache/cassandra-cpp-driver

No PostgreSQL server, pgvector extension binaries or browser runtime is bundled. The Docker images used by the checks are separate from application delivery.

- Manrope variable font: Copyright 2018 The Manrope Project Authors, SIL Open Font License 1.1. Bundled with all three editions; each ships the license beside the font (Windows `Assets/LICENSE-Manrope.txt`, macOS `Resources/ThirdParty/Manrope/OFL.txt`, Linux `share/doc/dbcowboy/manrope`).
