using System;
using System.Collections.Generic;
using System.IO;

internal sealed partial class PreviewRequest
{
    private sealed class SqliteSession
    {
        internal PreviewSqlite.Catalog Catalog;
        internal PreviewEdit.Version Version;
    }
    private SqliteSession sqliteSession;

    private string StageSqlite(FileStream source, string path, PreviewEdit.Version version,
        Dictionary<string, object> data, Func<bool> current)
    {
        PreviewSqlite.Catalog catalog;
        object first;
        string failure = PreviewSqlite.Open(source, path, current, out catalog, out first);
        if (failure != null) return failure;
        var tables = catalog.Names;
        bool limited = catalog.More;
        if (tables.Length > 1)
        {
            if (offerParts)
            {
                sqliteSession = new SqliteSession { Catalog = catalog, Version = version };
                OfferSessionParts(data, "sqlite", SqliteOperations);
            }
            else
            {
                tables = new[] { tables[0] };
                limited = true;
            }
        }
        data["sqlite"] = new { tables, tablesLimited = limited, first };
        return null;
    }

    internal object RequestSqlitePart(int index, Func<bool> current)
    {
        var session = sqliteSession;
        if (session == null || index < 0 || index >= session.Catalog.Names.Length || !current() || !LiveSession())
            return null;
        string path;
        using (linkedSource == null ? PreviewOverview.PinParents(Original) : null)
        using (var snapshot = OpenSnapshot(session.Version, out path))
        {
            var source = snapshot as FileStream ?? ((PreviewLinkedFile)snapshot).Stream;
            return PreviewSqlite.ReadTable(source, path, session.Catalog, index, current);
        }
    }
}
