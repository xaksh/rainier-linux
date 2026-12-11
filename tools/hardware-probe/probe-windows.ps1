# Query Windows' current Plug and Play records. No USB handles are opened.
$ErrorActionPreference = 'Stop'
$entries = @(Get-PnpDevice -PresentOnly | Where-Object {
    $_.InstanceId -match '^USB\\VID_0FCA&PID_[0-9A-F]{4}(?:&MI_[0-9A-F]{2})?\\'
})
$keys = @(
    'DEVPKEY_Device_ProblemCode'
    'DEVPKEY_Device_HardwareIds'
    'DEVPKEY_Device_CompatibleIds'
    'DEVPKEY_Device_Service'
    'DEVPKEY_Device_DriverInfPath'
)
$rows = @(foreach ($entry in $entries) {
    $hardware = [regex]::Match($entry.InstanceId, '(?i)VID_0FCA&PID_([0-9A-F]{4})(?:&MI_([0-9A-F]{2}))?')
    $properties = @{}
    Get-PnpDeviceProperty -InstanceId $entry.InstanceId -KeyName $keys | ForEach-Object {
        $properties[$_.KeyName] = $_.Data
    }
    $revision = $properties['DEVPKEY_Device_HardwareIds'] | ForEach-Object {
        if ($_ -match '^USB\\VID_0FCA&PID_[0-9A-F]{4}&REV_([0-9A-F]{4})(?:&MI_[0-9A-F]{2})?$') {
            $Matches[1].ToLowerInvariant()
        }
    } | Select-Object -First 1
    $service = $properties['DEVPKEY_Device_Service']
    $inf = $properties['DEVPKEY_Device_DriverInfPath']
    [pscustomobject]@{
        vendor = '0fca'
        product = $hardware.Groups[1].Value.ToLowerInvariant()
        interface = if ($hardware.Groups[2].Success) { $hardware.Groups[2].Value.ToLowerInvariant() } else { $null }
        class = $entry.Class
        status = $entry.Status
        problem_code = $properties['DEVPKEY_Device_ProblemCode']
        usb_revision = $revision
        compatible_ids = @($properties['DEVPKEY_Device_CompatibleIds'] | Where-Object {
            $_ -match '^USB\\(?:Class_[0-9A-F]{2}(?:&SubClass_[0-9A-F]{2})?(?:&Prot_[0-9A-F]{2})?|COMPOSITE)$'
        })
        driver_service = if ($service -match '^[A-Za-z0-9_-]+$') { $service }
        driver_inf = if ($inf -match '^[A-Za-z0-9_-]+\.inf$') { $inf }
    }
})
[pscustomobject]@{
    schema = 1
    source = 'Windows present PnP entries'
    captured_utc = [datetime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    entries = $rows
} | ConvertTo-Json -Depth 4
