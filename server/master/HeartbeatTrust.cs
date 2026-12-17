using System.Net.Security;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;

namespace VectorMaster;

internal static class HeartbeatTrust
{
    public static bool Matches(X509Certificate2? certificate, SslPolicyErrors errors,
        ReadOnlySpan<byte> expectedSha256, DateTime utcNow)
    {
        if (certificate is null || expectedSha256.Length != 32 ||
            (errors & ~SslPolicyErrors.RemoteCertificateChainErrors) != SslPolicyErrors.None ||
            utcNow < certificate.NotBefore.ToUniversalTime() || utcNow > certificate.NotAfter.ToUniversalTime())
            return false;
        return CryptographicOperations.FixedTimeEquals(
            certificate.GetCertHash(HashAlgorithmName.SHA256), expectedSha256);
    }
}