using System;
using System.Collections.Generic;
using System.IO;
using System.Web.Script.Serialization;

internal static class PreviewPreferences
{
    internal static bool FontEnabled(string path = null)
    {
        const int limit = 16 * 1024;
        path = path ?? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "FlashPeek", "preferences.json");
        try
        {
            using (var pins = PreviewOverview.PinParents(path))
            using (var input = PreviewLinkedFile.OpenLocal(path, FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                PreviewEdit.Version version;
                if (!PreviewEdit.IsLocalHandle(input, path, out version) || input.Length < 1 || input.Length > limit) return false;
                var bytes = new byte[(int)input.Length];
                if (PreviewRequest.Read(input, bytes) != bytes.Length) return false;
                var json = new JavaScriptSerializer { MaxJsonLength = limit, RecursionLimit = 65 };
                var data = json.Deserialize<Dictionary<string, object>>(
                    new System.Text.UTF8Encoding(false, true).GetString(bytes).TrimStart('\uFEFF'));
                object value;
                return data != null && data.TryGetValue("enableFontPreview", out value) && Object.Equals(value, true);
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        catch (ArgumentException) { }
        catch (InvalidOperationException) { }
        return false;
    }
}
