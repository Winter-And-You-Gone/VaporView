# Embedded first-run issuer. Its only output is passed to the parent process via a private pipe.
$ErrorActionPreference = 'Stop'
$key = [System.Security.Cryptography.RSACng]::new(3072)
try {
    $request = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new(
        'CN=VaporView Gateway', $key, [System.Security.Cryptography.HashAlgorithmName]::SHA256,
        [System.Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $san = [System.Security.Cryptography.X509Certificates.SubjectAlternativeNameBuilder]::new()
    foreach ($name in $env:VAPORVIEW_CERT_DNS.Split(',')) { $san.AddDnsName($name) }
    foreach ($ip in $env:VAPORVIEW_CERT_IP.Split(',')) { $san.AddIpAddress([System.Net.IPAddress]::Parse($ip)) }
    $request.CertificateExtensions.Add($san.Build())
    $request.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509BasicConstraintsExtension]::new($false, $false, 0, $true))
    $usage = [System.Security.Cryptography.X509Certificates.X509KeyUsageFlags]'DigitalSignature, KeyEncipherment'
    $request.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new($usage, $true))
    $oids = [System.Security.Cryptography.OidCollection]::new()
    [void]$oids.Add([System.Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.1'))
    $request.CertificateExtensions.Add([System.Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($oids, $false))
    $start = [DateTimeOffset]::UtcNow
    $cert = $request.CreateSelfSigned($start, $start.AddYears(10))
    $pem = @(
        '-----BEGIN PRIVATE KEY-----'
        [Convert]::ToBase64String($key.Key.Export([System.Security.Cryptography.CngKeyBlobFormat]::Pkcs8PrivateBlob), 'InsertLineBreaks')
        '-----END PRIVATE KEY-----'
        '-----BEGIN CERTIFICATE-----'
        [Convert]::ToBase64String($cert.RawData, 'InsertLineBreaks')
        '-----END CERTIFICATE-----'
    ) -join "`n"
    Add-Type -AssemblyName System.Security
    $protected = [System.Security.Cryptography.ProtectedData]::Protect([Text.Encoding]::ASCII.GetBytes($pem),
        $null, [System.Security.Cryptography.DataProtectionScope]::CurrentUser)
    [Convert]::ToBase64String($protected)
} finally {
    if ($cert) { $cert.Dispose() }
    $key.Dispose()
}
