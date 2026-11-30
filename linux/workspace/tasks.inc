// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void execute(std::string address, std::function<Result(Database&)> action, Completion complete,
                 std::optional<std::string> credential = std::nullopt, std::shared_ptr<SQLCancellation> cancellation = {}) {
        perform(std::move(address), [action = std::move(action), cancellation](const auto& url, const auto& secret) {
            if (cancellation) cancellation->checkpoint();
            Database db(url, secret);
            return cancellation ? db.cancellableOperation(*cancellation, action) : action(db);
        }, std::move(complete), credential.value_or(password), "Reading PostgreSQL…", cancellation);
    }

    void perform(std::string address, std::function<Result(const std::string&, const std::string&)> action,
                 Completion complete, std::string credential, const char* progress = "Reading PostgreSQL…",
                 std::shared_ptr<SQLCancellation> cancellation = {}, SQLDiagnostic diagnose = {},
                 ConnectionDiagnostic reportConnectionFailure = {}) {
        if (busy) return;
        busy = true;
        sqlCancellation = std::move(cancellation);
        cancellingSQL = false;
        updateControls();
        gtk_label_set_text(GTK_LABEL(status), progress);
        g_application_hold(G_APPLICATION(app));
        auto request = new Request{this, std::move(complete), {}, {}, std::move(diagnose), {}, std::move(reportConnectionFailure), {}};
        std::thread([request, address = std::move(address), action = std::move(action),
                     credential = std::move(credential)] {
            try {
                request->result = action(address, credential);
            } catch (const PostgresStatementError& error) {
                request->error = error.what();
                if (request->diagnose) request->statementError = error;
            } catch (const ConnectionProbeFailure& error) {
                request->error = error.what();
                if (request->reportConnectionFailure) request->connectionFailure = error;
            } catch (const std::exception& error) {
                request->error = error.what();
            }
            g_idle_add([](gpointer data) -> gboolean {
                std::unique_ptr<Request> finished(static_cast<Request*>(data));
                auto& self = *finished->workspace;
                self.busy = false;
                self.sqlCancellation.reset();
                self.cancellingSQL = false;
                if (!self.closing) {
                    if (finished->error.empty()) {
                        gtk_label_set_text(GTK_LABEL(self.status), self.sessionModeText());
                        finished->complete(std::move(finished->result));
                    } else {
                        gtk_label_set_text(GTK_LABEL(self.status), finished->error.c_str());
                        if (finished->statementError) finished->diagnose(*finished->statementError);
                        if (finished->reportConnectionFailure) finished->reportConnectionFailure(finished->connectionFailure);
                    }
                    self.updateControls();
                }
                g_application_release(G_APPLICATION(self.app));
                return G_SOURCE_REMOVE;
            }, request);
        }).detach();
    }

    void cancelSQL() {
        auto cancellation = sqlCancellation;
        if (!cancellation || cancellingSQL) return;
        if (!cancellation->request()) {
            sqlCancellation.reset();
            updateControls();
            return;
        }
        cancellingSQL = true;
        updateControls();
        const char* message = "Cancelling SQL…";
        switch (cancellation->kind) {
            case SQLCancellation::Kind::read: message = "Cancelling PostgreSQL read…"; break;
            case SQLCancellation::Kind::stagedChanges: message = "Cancelling staged changes…"; break;
            case SQLCancellation::Kind::extensionChange: message = "Cancelling extension change…"; break;
            case SQLCancellation::Kind::sql: break;
        }
        gtk_label_set_text(GTK_LABEL(status), message);
        g_application_hold(G_APPLICATION(app));
        struct Signal {
            Workspace* workspace;
            std::shared_ptr<SQLCancellation> token;
            bool sent = false, failed = false;
        };
        auto signal = new Signal{this, cancellation};
        std::thread([signal, address = uri, credential = password] {
            try { signal->sent = Database::cancel(*signal->token, address, credential); }
            catch (const std::exception&) { signal->failed = true; }
            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<Signal> signal(static_cast<Signal*>(data));
                auto& self = *signal->workspace;
                if (!self.closing && self.sqlCancellation == signal->token && !signal->sent) {
                    gtk_label_set_text(GTK_LABEL(self.status), signal->failed ?
                        "Could not interrupt PostgreSQL. The run will stop at the next statement boundary." :
                        "Waiting for PostgreSQL to stop at the next statement boundary…");
                }
                g_application_release(G_APPLICATION(self.app));
                return G_SOURCE_REMOVE;
            }, signal);
        }).detach();
    }
