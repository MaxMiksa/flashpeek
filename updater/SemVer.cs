using System;
using System.Text.RegularExpressions;

internal sealed class SemVer : IComparable<SemVer>
{
    private static readonly Regex Pattern = new Regex(
        @"\A(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?\z",
        RegexOptions.CultureInvariant);
    private readonly string[] core, prerelease;

    internal SemVer(string value)
    {
        var match = Pattern.Match(value ?? "");
        if (!match.Success) throw new FormatException("Invalid semantic version: " + value);
        core = new[] { match.Groups[1].Value, match.Groups[2].Value, match.Groups[3].Value };
        prerelease = match.Groups[4].Success ? match.Groups[4].Value.Split('.') : new string[0];
        foreach (string part in prerelease)
            if (part.Length > 1 && part[0] == '0' && Numeric(part))
                throw new FormatException("Invalid leading zero in version: " + value);
    }

    private static bool Numeric(string part)
    {
        foreach (char c in part) if (c < '0' || c > '9') return false;
        return true;
    }

    private static int CompareNumber(string a, string b)
    {
        return a.Length == b.Length ? String.CompareOrdinal(a, b) : a.Length.CompareTo(b.Length);
    }

    public int CompareTo(SemVer other)
    {
        for (int i = 0; i < core.Length; i++)
        {
            int order = CompareNumber(core[i], other.core[i]);
            if (order != 0) return order;
        }
        if (prerelease.Length == 0 || other.prerelease.Length == 0)
            return (prerelease.Length == 0).CompareTo(other.prerelease.Length == 0);
        for (int i = 0; i < Math.Min(prerelease.Length, other.prerelease.Length); i++)
        {
            string a = prerelease[i], b = other.prerelease[i];
            bool x = Numeric(a), y = Numeric(b);
            int order = x != y ? (x ? -1 : 1) : x ? CompareNumber(a, b) : String.CompareOrdinal(a, b);
            if (order != 0) return order;
        }
        return prerelease.Length.CompareTo(other.prerelease.Length);
    }
}
