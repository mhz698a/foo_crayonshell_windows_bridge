; CrayonShell Windows Bridge Event Log message table.
; Event IDs are used by RegisterEventSourceW and ReportEventW.

SeverityNames=(
    Success=0x0:STATUS_SEVERITY_SUCCESS
    Informational=0x1:STATUS_SEVERITY_INFORMATIONAL
    Warning=0x2:STATUS_SEVERITY_WARNING
    Error=0x3:STATUS_SEVERITY_ERROR
)

FacilityNames=(
    System=0x0:FACILITY_SYSTEM
    Application=0x1:FACILITY_APPLICATION
)

LanguageNames=(
    English=0x409:MSG00409
)

MessageIdTypedef=DWORD

MessageId=0x1001
Severity=Error
Facility=Application
SymbolicName=CRAYONSHELL_EVENT_ERROR
Language=English
%1: %2 operation "%3" failed. Win32 error: %4. HRESULT: %5. Explorer PID: %6. Details: %7
.

MessageId=0x1002
Severity=Warning
Facility=Application
SymbolicName=CRAYONSHELL_EVENT_WARNING
Language=English
%1: %2 reports a warning during "%3". Win32 status: %4. HRESULT: %5. Explorer PID: %6. Details: %7
.

MessageId=0x1003
Severity=Informational
Facility=Application
SymbolicName=CRAYONSHELL_EVENT_INFORMATION
Language=English
%1: %2 reports "%3". Win32 status: %4. HRESULT: %5. Explorer PID: %6. Details: %7
.
