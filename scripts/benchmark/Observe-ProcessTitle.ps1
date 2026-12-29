# Timestamp input/output is owned by the caller. This is passive process metadata;
# it does not send input or capture the desktop.
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
[Console]::WriteLine('ready')
while ($null -ne ($line = [Console]::ReadLine())) {
    $titles = foreach ($idText in $line.Split(',')) {
        if (!$idText) { continue }
        $p = $null
        try {
            $p = [Diagnostics.Process]::GetProcessById([int]$idText)
            $title = $p.MainWindowTitle
            if ($title) { [pscustomobject]@{ id = $p.Id; title = $title } }
        } catch [ArgumentException], [InvalidOperationException], [ComponentModel.Win32Exception] {
            # The process can exit between enumeration and observation.
        } finally {
            if ($null -ne $p) { $p.Dispose() }
        }
    }
    [Console]::WriteLine((ConvertTo-Json -InputObject @($titles) -Compress))
}
