[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$InviteFile,
    [Parameter(Mandatory)][ValidatePattern('^[a-z0-9-]{1,64}$')][string]$Player,
    [Parameter(Mandatory)][string]$CredentialFile
)

$ErrorActionPreference = 'Stop'
$file = [IO.Path]::GetFullPath($InviteFile)
$credential = [IO.Path]::GetFullPath($CredentialFile)
if (Test-Path -LiteralPath $credential) { throw 'Choose a new protected credential file.' }
$credentialDirectory = Split-Path $credential
New-Item -ItemType Directory -Force -Path $credentialDirectory | Out-Null
$stream = [IO.File]::Open($credential, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
$stream.Dispose()
$acl = [Security.AccessControl.FileSecurity]::new()
$acl.SetAccessRuleProtection($true, $false)
$identity = [Security.Principal.WindowsIdentity]::GetCurrent().User
$rule = [Security.AccessControl.FileSystemAccessRule]::new($identity, 'FullControl', 'Allow')
$acl.AddAccessRule($rule)
Set-Acl -LiteralPath $credential -AclObject $acl
if (Test-Path -LiteralPath $file -PathType Leaf) {
    $invites = Get-Content -Raw -LiteralPath $file | ConvertFrom-Json -AsHashtable
} else {
    $invites = @{}
}
foreach ($id in @($invites.Keys)) {
    if ($invites[$id] -ceq $Player) { $invites.Remove($id) }
}
$token = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32)).ToLowerInvariant()
$digest = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::ASCII.GetBytes($token))).ToLowerInvariant()
$invites[$digest] = $Player
$pending = "$file.$PID.tmp"
[IO.File]::WriteAllText($pending, ($invites | ConvertTo-Json))
[IO.File]::Move($pending, $file, $true)
[IO.File]::WriteAllText($credential, $token)
Write-Output "Invitation saved to the protected credential file: $credential"