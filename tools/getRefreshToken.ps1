<#
    Obtains a Spotify OAuth2 refresh token using the Authorization Code flow
    and writes it into config.ini (refreshToken=...).

    Prerequisites (Spotify developer dashboard -> your app -> Settings):
      - Redirect URI: http://127.0.0.1:8888/callback  (must match exactly)
      - APIs used: Web API
      - clientId and clientSecret already filled in config.ini

    Usage:
      powershell -ExecutionPolicy Bypass -File tools\getRefreshToken.ps1
#>
param(
    [string]$ConfigPath = (Join-Path $PSScriptRoot '..\config.ini'),
    [int]$Port = 8888
)

$ErrorActionPreference = 'Stop'

$redirectUri = "http://127.0.0.1:$Port/callback"
$scopes = @(
    'user-read-playback-state',
    'user-modify-playback-state',
    'user-read-currently-playing',
    'playlist-read-private',
    'playlist-read-collaborative'
) -join ' '

$ConfigPath = (Resolve-Path -LiteralPath $ConfigPath).Path
$lines = [System.IO.File]::ReadAllLines($ConfigPath)

function Get-IniValue([string]$name) {
    foreach ($line in $lines) {
        if ($line -match "^\s*$name\s*=\s*(.*)$") {
            return $Matches[1].Trim()
        }
    }

    return $null
}

$clientId = Get-IniValue 'clientId'
$clientSecret = Get-IniValue 'clientSecret'
if (-not $clientId -or $clientId.StartsWith('<') -or -not $clientSecret -or $clientSecret.StartsWith('<')) {
    throw "Fill in clientId and clientSecret in $ConfigPath first."
}

$state = [guid]::NewGuid().ToString('N')
$authUrl = 'https://accounts.spotify.com/authorize' +
    '?response_type=code' +
    '&client_id=' + [uri]::EscapeDataString($clientId) +
    '&scope=' + [uri]::EscapeDataString($scopes) +
    '&redirect_uri=' + [uri]::EscapeDataString($redirectUri) +
    '&state=' + $state

# Minimal HTTP listener on loopback (TcpListener needs no admin rights / URL ACL)
$listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, $Port)
$listener.Start()

Write-Host "Opening browser for Spotify login..."
Write-Host "If it doesn't open, browse to:`n$authUrl`n"
Start-Process $authUrl
Write-Host "Waiting for redirect to $redirectUri ..."

$query = @{}
try {
    while ($true) {
        $client = $listener.AcceptTcpClient()
        $stream = $client.GetStream()
        $reader = [System.IO.StreamReader]::new($stream)
        $requestLine = $reader.ReadLine()
        $target = if ($requestLine) { ($requestLine -split ' ')[1] } else { '' }

        $isCallback = $target -like '/callback*'
        $body = if ($isCallback) {
            '<html><body><h3>Done. You can close this tab and return to the terminal.</h3></body></html>'
        } else {
            '<html><body>Not found</body></html>'
        }
        $status = if ($isCallback) { '200 OK' } else { '404 Not Found' }
        $bytes = [System.Text.Encoding]::UTF8.GetBytes($body)
        $header = "HTTP/1.1 $status`r`nContent-Type: text/html; charset=utf-8`r`nContent-Length: $($bytes.Length)`r`nConnection: close`r`n`r`n"
        $headerBytes = [System.Text.Encoding]::ASCII.GetBytes($header)
        $stream.Write($headerBytes, 0, $headerBytes.Length)
        $stream.Write($bytes, 0, $bytes.Length)
        $stream.Flush()
        $client.Close()

        if (-not $isCallback) {
            continue
        }

        $qs = ($target -split '\?', 2)[1]
        if ($qs) {
            foreach ($pair in $qs -split '&') {
                $kv = $pair -split '=', 2
                $query[$kv[0]] = if ($kv.Count -gt 1) { [uri]::UnescapeDataString($kv[1]) } else { '' }
            }
        }

        break
    }
}
finally {
    $listener.Stop()
}

if ($query['error']) {
    throw "Authorization failed: $($query['error'])"
}

if ($query['state'] -ne $state) {
    throw 'State mismatch; aborting.'
}

if (-not $query['code']) {
    throw 'No authorization code received.'
}

$basic = [Convert]::ToBase64String([System.Text.Encoding]::ASCII.GetBytes("${clientId}:${clientSecret}"))
$token = Invoke-RestMethod -Method Post -Uri 'https://accounts.spotify.com/api/token' `
    -Headers @{ Authorization = "Basic $basic" } `
    -ContentType 'application/x-www-form-urlencoded' `
    -Body @{ grant_type = 'authorization_code'; code = $query['code']; redirect_uri = $redirectUri }

if (-not $token.refresh_token) {
    throw 'Token response did not contain a refresh_token.'
}

# Write the refresh token back into config.ini
$found = $false
for ($i = 0; $i -lt $lines.Count; $i++) {
    if ($lines[$i] -match '^\s*refreshToken\s*=') {
        $lines[$i] = "refreshToken=$($token.refresh_token)"
        $found = $true
    }
}

if (-not $found) {
    throw "No refreshToken= line found in $ConfigPath"
}

[System.IO.File]::WriteAllLines($ConfigPath, $lines, [System.Text.UTF8Encoding]::new($false))

Write-Host "Refresh token saved to $ConfigPath"
Write-Host "Granted scopes: $($token.scope)"
