using System.Globalization;
using System.Text;

namespace DbCowboy;

internal readonly record struct ResultValueOrder(string? Text, ResultValueOrder.Number? Numeric) : IComparable<ResultValueOrder>
{
    internal readonly record struct Number(int Sign, long Power, string Digits) : IComparable<Number>
    {
        public int CompareTo(Number other)
        {
            if (Sign != other.Sign) return Sign.CompareTo(other.Sign);
            int magnitude = Power.CompareTo(other.Power);
            if (magnitude == 0) magnitude = Math.Sign(string.CompareOrdinal(Digits, other.Digits));
            return Sign * magnitude;
        }
    }

    public static ResultValueOrder From(object value)
    {
        if (value == DBNull.Value) return default;
        var text = Convert.ToString(value, CultureInfo.InvariantCulture) ?? "";
        return new ResultValueOrder(text, ParseNumber(text));
    }

    static Number? ParseNumber(string text)
    {
        if (text.Length == 0) return null;
        int start = text[0] is '+' or '-' ? 1 : 0;
        var digits = new StringBuilder();
        int? decimalPoint = null;
        int exponent = 0;
        for (int i = start; i < text.Length; i++)
        {
            char character = text[i];
            if (character is >= '0' and <= '9') digits.Append(character);
            else if (character == '.' && decimalPoint is null) decimalPoint = digits.Length;
            else if (character is 'e' or 'E' && int.TryParse(text.AsSpan(i + 1), NumberStyles.AllowLeadingSign,
                         CultureInfo.InvariantCulture, out exponent) && !text.Contains('\0')) break;
            else return null;
        }
        if (digits.Length == 0) return null;
        int first = 0;
        while (first < digits.Length && digits[first] == '0') first++;
        if (first == digits.Length) return new Number(0, 0, "");
        int last = digits.Length - 1;
        while (digits[last] == '0') last--;
        // The power locates the first significant digit relative to the decimal point.
        return new Number(text[0] == '-' ? -1 : 1, (long)exponent + (decimalPoint ?? digits.Length) - first,
            digits.ToString(first, last - first + 1));
    }

    public int CompareTo(ResultValueOrder other)
    {
        if (Text is null) return other.Text is null ? 0 : -1;
        if (other.Text is null) return 1;
        if (Numeric is { } first) return other.Numeric is { } second ? first.CompareTo(second) : -1;
        return other.Numeric.HasValue ? 1 : StringComparer.OrdinalIgnoreCase.Compare(Text, other.Text);
    }
}
