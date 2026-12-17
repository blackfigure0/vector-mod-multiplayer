using System.Security.Claims;
using System.Security.Cryptography;
using System.Text;
using Microsoft.AspNetCore.Authentication.Cookies;

namespace VectorAdmin;

internal sealed class AdminAccess
{
    private readonly byte[] passwordDigest;
    private readonly object gate = new();
    private string? activeSession;

    internal AdminAccess(string passwordPath)
    {
        using var passwordFile = AdminFiles.OpenRead(passwordPath);
        if (passwordFile.Length is < 24 or > 1024)
            throw new InvalidDataException("The password file must contain a password of at least 24 characters.");
        using var reader = new StreamReader(passwordFile, new UTF8Encoding(false, true));
        var password = reader.ReadToEnd().TrimEnd('\r', '\n');
        if (password.Length is < 24 or > 256 || password.Any(char.IsControl) || string.IsNullOrWhiteSpace(password))
            throw new InvalidDataException("Use a single long password of 24 to 256 characters.");
        passwordDigest = SHA256.HashData(Encoding.UTF8.GetBytes(password));
    }

    internal ClaimsPrincipal? Unlock(string? password)
    {
        if (password is null || password.Length > 256 ||
            !CryptographicOperations.FixedTimeEquals(passwordDigest, SHA256.HashData(Encoding.UTF8.GetBytes(password))))
            return null;
        var session = Convert.ToHexStringLower(RandomNumberGenerator.GetBytes(32));
        lock (gate) activeSession = session;
        return new ClaimsPrincipal(new ClaimsIdentity(
            [new Claim(ClaimTypes.Name, "Owner"), new Claim(ClaimTypes.Sid, session)],
            CookieAuthenticationDefaults.AuthenticationScheme));
    }

    internal bool IsActive(ClaimsPrincipal? principal)
    {
        lock (gate) return activeSession is not null && principal?.FindFirstValue(ClaimTypes.Sid) == activeSession;
    }

    internal void Lock(ClaimsPrincipal principal)
    {
        lock (gate)
        {
            if (principal.FindFirstValue(ClaimTypes.Sid) == activeSession) activeSession = null;
        }
    }
}