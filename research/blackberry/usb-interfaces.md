# SQR100-3 USB evidence

The connected Q5 running BB10 OS 10.3.2.2639 presented USB vendor/product **0fca:8017** and USB device revision **0240**. Windows reported the revision in its hardware IDs for the composite parent and each child. This USB release field carries no evidence of the Qualcomm silicon stepping. [Sanitized PnP capture](usb-pnp-detail-2026-12-06.json), [Microsoft USB identifier definitions](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/standard-usb-identifiers)

| Windows PnP entry | Compatible ID class / subclass / protocol | Bound driver | Evidence |
| --- | --- | --- | --- |
| Composite parent | USB composite | usbccgp / usb.inf | VERIFIED on Windows |
| MI_00 | 02 / 0d / 00 | UsbNcm / usbncm.inf | VERIFIED CDC Network Control Model |
| MI_02 | 02 / 0d / 00 | UsbNcm / usbncm.inf | VERIFIED CDC Network Control Model |
| MI_04 | ff / 01 / ff | None, problem code 28 | VERIFIED vendor-specific interface |

Windows may describe an interface collection using its first interface number. This capture establishes which functions Windows enumerated and which classes it used for matching. Endpoint layout and alternate settings remain unmeasured. [USB class definitions](https://www.usb.org/defined-class-codes), [Windows USB class drivers](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/supported-usb-classes), [Windows composite enumeration](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/support-for-interface-collections)

## Historical driver match

Both Microsoft-hosted driver archives contain a signed RimUsbNT.inf that maps the exact USB hardware ID ending in 8017&MI_04 to BlackBerry Device and the RimUsb service, with separate x86 and x64 install sections. The CAB's INF contains a wider match table than the Update Catalog web listing's Supported Hardware IDs. On this host, SignTool verified each INF against its accompanying catalog under the default Authenticode policy. The signer was Microsoft Windows Hardware Compatibility Publisher in both cases.

| DriverVer | Microsoft update record | CAB SHA-256 | INF SHA-256 |
| --- | --- | --- | --- |
| 4.2.0.37, 2015-08-21 | [38a5b098-3c26-4be7-a17e-557c447c984d](https://www.catalog.update.microsoft.com/ScopedViewInline.aspx?updateid=38a5b098-3c26-4be7-a17e-557c447c984d) | c32284f7748d992cb2808e9c30d71d11b875a0656c738b71031837a4d14dbe5c | 2e2b51c408d8ed99467b4e2cc32ca27c647d186d3d92841622604d8f42f913af |
| 4.2.0.35, 2015-01-07 | [412207e9-5626-4c17-92ef-789249dbc5a8](https://www.catalog.update.microsoft.com/ScopedViewInline.aspx?updateid=412207e9-5626-4c17-92ef-789249dbc5a8) | c2585a49f5593e92484e2a368d5936e704525c04b55663e7da5dcff48394ad53 | 9876ebc7c4dbdf795dcbbf470255c09ebbc4f3f76eb92b81a6e66fcba108ebbb |

The preserved CABs and extracted metadata are local, ignored artifacts. The verification command was `signtool verify /pa /v /c rimusbnt.cat RimUsbNT.inf`. The driver was examined offline. Runtime compatibility with Windows 11, the application protocol and availability of any stock diagnostic access remain UNKNOWN.
