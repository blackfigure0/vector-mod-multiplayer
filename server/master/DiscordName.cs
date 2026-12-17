using System.Globalization;
using System.Text;
using System.Text.Json;

namespace VectorMaster;

internal sealed record DiscordProfile(string Player, string? Nickname = null);

internal static class DiscordName
{
    public static string? Read(JsonElement user) => Field(user, "global_name") ?? Field(user, "username");

    private static string? Field(JsonElement user, string key) =>
        user.TryGetProperty(key, out var value) && value.ValueKind == JsonValueKind.String
            ? Normalize(value.GetString()) : null;

    public static string? Normalize(string? value)
    {
        if (string.IsNullOrWhiteSpace(value) || value.Length > 256) return null;
        var name = value.Trim().Normalize();
        var result = new StringBuilder();
        var points = 0;
        var bytes = 0;
        var elements = StringInfo.GetTextElementEnumerator(name);
        while (elements.MoveNext())
        {
            var element = elements.GetTextElement();
            foreach (var rune in element.EnumerateRunes())
            {
                if (Rune.GetUnicodeCategory(rune) is UnicodeCategory.Control or UnicodeCategory.Format
                    or UnicodeCategory.LineSeparator or UnicodeCategory.ParagraphSeparator
                    or UnicodeCategory.PrivateUse or UnicodeCategory.OtherNotAssigned) return null;
                ++points;
                bytes += rune.Utf8SequenceLength;
            }
            if (points > 24 || bytes > 72) break;
            result.Append(element);
        }
        var text = result.ToString().TrimEnd();
        return text.EnumerateRunes().Any(rune => Rune.IsLetterOrDigit(rune) || Rune.IsPunctuation(rune)
            || Rune.IsSymbol(rune)) ? text : null;
    }
}