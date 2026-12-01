namespace DbCowboy;

// Reviewed row edits for engines that can't apply a batch in one transaction (README, Cassandra and ScyllaDB): they
// write the changes one at a time, each with its own conflict check, and stop at the first conflict or error. The
// window (MainWindow.EngineChanges.cs) asks an editor for these when it implements them; an editor that doesn't
// (MySQL, MariaDB, SQLite) keeps the one-transaction wording and behaviour.

/// <summary>An engine that applies a staged batch change by change.</summary>
internal interface IEngineStepwiseEditor : IEngineEditor
{
    /// <summary>How the batch is applied, for the review in place of "applies the remaining changes in one transaction".</summary>
    string ApplyGuidance { get; }

    /// <summary>How typed values become column values, for the row dialog.</summary>
    string ValueNote { get; }

    /// <summary>The change's values as the engine writes them: before → after for an edit, the values of an insert.</summary>
    string ReviewValues(EngineChange change);

    /// <summary>Why a change can't be staged as a whole (an insert without its whole key, say), or null.</summary>
    string? CheckChange(EngineChange change);
}

/// <summary>
/// Apply stopped after the first <see cref="Applied"/> changes of the batch were written. They stay written; the
/// window keeps the rest staged. The message says what was and wasn't written.
/// </summary>
internal sealed class EnginePartialApplyException(string message, int applied) : InvalidOperationException(message)
{
    public int Applied { get; } = applied;
}
