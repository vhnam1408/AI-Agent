param(
    [Parameter(Mandatory = $true)]
    [string]$BaseUrl,
    [string]$Runner = "$PSScriptRoot/../build/bm05/run_eval.exe"
)

$ErrorActionPreference = 'Stop'
$BaseUrl = $BaseUrl.TrimEnd('/')
if ($BaseUrl -cnotmatch '^https://[a-z0-9-]+\.ngrok-free\.dev$') {
    throw 'Use the HTTPS base URL printed by cell 9, without credentials or /api/chat.'
}
if (!(Test-Path -LiteralPath $Runner -PathType Leaf)) { throw 'Build run_eval first.' }

# Never put the password in command arguments, history, or the parent environment.
Add-Type -AssemblyName System.Net.Http
$handler = [System.Net.Http.HttpClientHandler]::new()
$handler.AllowAutoRedirect = $false
$http = [System.Net.Http.HttpClient]::new($handler)
$http.DefaultRequestHeaders.Add('ngrok-skip-browser-warning', '1')
$outDir = "$PSScriptRoot/../output/bm05-live"
$model = 'qwen3.8:27b'
try {
    $url = "$BaseUrl/api/tags"
    $probe = $http.GetAsync($url).GetAwaiter().GetResult()
    if ([int]$probe.StatusCode -ne 401) { throw "Expected 401, got $([int]$probe.StatusCode). Stopping." }
    $secret = Read-Host 'EDUSCHEDULE_API_PASSWORD' -AsSecureString
    $cred = [pscredential]::new('eduschedule', $secret)
    $bytes = [Text.Encoding]::UTF8.GetBytes('eduschedule:' + $cred.GetNetworkCredential().Password)
    $http.DefaultRequestHeaders.Authorization = [System.Net.Http.Headers.AuthenticationHeaderValue]::new(
        'Basic', [Convert]::ToBase64String($bytes))
    $tags = $http.GetAsync($url).GetAwaiter().GetResult()
    if ([int]$tags.StatusCode -ne 200) { throw "Authenticated tags returned $([int]$tags.StatusCode)" }
    $data = $tags.Content.ReadAsStringAsync().GetAwaiter().GetResult() | ConvertFrom-Json
    $match = $data.models | Where-Object { $_.name -eq $model }
    if ($match.digest -ne 'aaee06c39dcf2437cde036998d960e1fc1494b8191be7cc9657d01e509097813' -or
        $match.details.quantization_level -ne 'Q4_K_M') { throw 'Model identity mismatch' }
    Write-Host 'Local API and model identity: PASS'
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.UseShellExecute = $false
    $start.FileName = (Resolve-Path -LiteralPath $Runner).Path
    $start.WorkingDirectory = (Resolve-Path "$PSScriptRoot/..").Path
    $start.EnvironmentVariables['PATH'] = "C:\msys64\ucrt64\bin;C:\Program Files\Git\ucrt64\bin;$env:PATH"
    $start.Arguments = "--tasks benchmark/fixtures/r15.json --task BM-05 --mode ollama --model $model --output output/bm05-live"
    $start.EnvironmentVariables['EDUSCHEDULE_API_BASE_URL'] = $BaseUrl
    $start.EnvironmentVariables['EDUSCHEDULE_API_PASSWORD'] = $cred.GetNetworkCredential().Password
    $proc = [Diagnostics.Process]::Start($start)
    $start.EnvironmentVariables.Remove('EDUSCHEDULE_API_PASSWORD')
    $proc.WaitForExit()
    if ($proc.ExitCode -notin 0,2) { throw "Runner exit $($proc.ExitCode)" }
    (Get-Content "$outDir/eval_summary.json" -Raw -Encoding UTF8 | ConvertFrom-Json).results |
        Select-Object task_id, status, passed, score, duration_ms, total_tokens, failure_reason
    exit $proc.ExitCode
} finally {
    $http.Dispose()
    if ($bytes) { [Array]::Clear($bytes, 0, $bytes.Length) }
    if ($secret) { $secret.Dispose() }
}
