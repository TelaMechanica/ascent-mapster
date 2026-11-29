$ErrorActionPreference='Stop'
try {
 Add-Type -Path (Join-Path $PSScriptRoot 'map_compositor.cs') -ReferencedAssemblies System.Drawing,System.Web.Extensions
 [AscentGrgWorker]::Run()
} catch {
 [Console]::Out.WriteLine((@{error=$_.Exception.Message} | ConvertTo-Json -Compress))
 [Console]::Out.Flush()
 exit 1
}
