import ctypes
from ctypes import wintypes as wt
user32=ctypes.WinDLL("user32")
class DEVMODEW(ctypes.Structure):
    _fields_=[("dmDeviceName",wt.WCHAR*32),("dmSpecVersion",wt.WORD),("dmDriverVersion",wt.WORD),("dmSize",wt.WORD),("dmDriverExtra",wt.WORD),("dmFields",wt.DWORD),("dmPositionX",ctypes.c_long),("dmPositionY",ctypes.c_long),("dmDisplayOrientation",wt.DWORD),("dmDisplayFixedOutput",wt.DWORD),("dmColor",wt.SHORT),("dmDuplex",wt.SHORT),("dmYResolution",wt.SHORT),("dmTTOption",wt.SHORT),("dmCollate",wt.SHORT),("dmFormName",wt.WCHAR*32),("dmLogPixels",wt.WORD),("dmBitsPerPel",wt.DWORD),("dmPelsWidth",wt.DWORD),("dmPelsHeight",wt.DWORD),("dmDisplayFlags",wt.DWORD),("dmDisplayFrequency",wt.DWORD),("dmICMMethod",wt.DWORD),("dmICMIntent",wt.DWORD),("dmMediaType",wt.DWORD),("dmDitherType",wt.DWORD),("dmReserved1",wt.DWORD),("dmReserved2",wt.DWORD),("dmPanningWidth",wt.DWORD),("dmPanningHeight",wt.DWORD)]
user32.SetProcessDPIAware()
dm=DEVMODEW(); dm.dmSize=ctypes.sizeof(dm)
ENUM_CURRENT_SETTINGS=-1
for mode in (ENUM_CURRENT_SETTINGS,0):
    ok=user32.EnumDisplaySettingsW(None,mode,ctypes.byref(dm))
    print("mode",mode,"ok",ok,"size",dm.dmPelsWidth,dm.dmPelsHeight,"hz",dm.dmDisplayFrequency,"bpp",dm.dmBitsPerPel,"logical",333 if False else "")
r=wt.RECT(); user32.SystemParametersInfoW(48,0,ctypes.byref(r),0); print("workarea",r.left,r.top,r.right,r.bottom)
