#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>

#include "../metal-backend/metal_backend.h"

#include <signal.h>

@interface XmtlLauncherDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (strong) NSWindow* window;
@property (strong) NSTextField* gpuStatusLabel;
@property (strong) NSTextField* exePathField;
@property (strong) NSTextField* argsField;
@property (strong) NSTextField* budgetField;
@property (strong) NSPopUpButton* runnerPopup;
@property (strong) NSButton* headlessCheck;
@property (strong) NSButton* inspectBtn;
@property (strong) NSButton* testBtn;
@property (strong) NSButton* launchBtn;
@property (strong) NSButton* stopBtn;
@property (strong) NSTextView* logView;
@property (strong) NSTask* activeGameTask;
@property (strong) NSTask* activeHostTask;
@property (copy)   NSString* projectRoot;
@end

@implementation XmtlLauncherDelegate

- (NSString*)detectProjectRoot {
    // When running from build/XboxMetalLauncher.app/Contents/MacOS/... walk up to repo root.
    NSString* bundlePath = [[NSBundle mainBundle] bundlePath];
    NSString* buildDir = [bundlePath stringByDeletingLastPathComponent];
    NSString* candidate = [buildDir stringByDeletingLastPathComponent];
    NSFileManager* fm = [NSFileManager defaultManager];
    if ([fm fileExistsAtPath:[candidate stringByAppendingPathComponent:@"tools/pe_inspector.py"]]) {
        return candidate;
    }
    return @"/Users/aditay/Projects/xbox-metal-layer";
}

- (void)appendLog:(NSString*)text {
    dispatch_async(dispatch_get_main_queue(), ^{
        NSAttributedString* attr = [[NSAttributedString alloc]
            initWithString:text
                attributes:@{
                    NSFontAttributeName: [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightRegular],
                    NSForegroundColorAttributeName: [NSColor colorWithWhite:0.90 alpha:1.0]
                }];
        [[self.logView textStorage] appendAttributedString:attr];
        [self.logView scrollRangeToVisible:NSMakeRange(self.logView.string.length, 0)];
    });
}

- (void)setBusy:(BOOL)busy {
    dispatch_async(dispatch_get_main_queue(), ^{
        self.inspectBtn.enabled = !busy;
        self.testBtn.enabled = !busy;
        self.launchBtn.enabled = !busy;
        self.stopBtn.enabled = busy;
    });
}

- (void)refreshGpuInfo {
    xmtl::MetalBackend gpu;
    if (!gpu.initialize()) {
        self.gpuStatusLabel.stringValue = @"Metal GPU: Not detected";
        return;
    }
    XmtlAdapterInfo info = gpu.adapter_info();
    double ramGiB = info.unified_memory_bytes / (1024.0 * 1024.0 * 1024.0);
    double budgetMiB = info.recommended_vram_budget / (1024.0 * 1024.0);
    self.gpuStatusLabel.stringValue = [NSString stringWithFormat:
        @"GPU: %s  |  Unified RAM: %.1f GiB  |  Default Budget: %.0f MiB  |  Mesh:%u  RT:%u  FastIO:%u",
        info.device_name, ramGiB, budgetMiB,
        info.supports_mesh_shaders, info.supports_raytracing, info.supports_fast_io];
    self.budgetField.stringValue = [NSString stringWithFormat:@"%.0f", budgetMiB];
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    (void)notification;
    self.projectRoot = [self detectProjectRoot];

    NSRect frame = NSMakeRect(140, 140, 820, 580);
    self.window = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    self.window.title = @"Xbox-to-Metal Layer";
    self.window.delegate = self;
    self.window.minSize = NSMakeSize(700, 480);

    NSView* root = self.window.contentView;

    // 1. GPU status banner
    self.gpuStatusLabel = [NSTextField labelWithString:@"Detecting Metal GPU..."];
    self.gpuStatusLabel.frame = NSMakeRect(20, 534, 780, 22);
    self.gpuStatusLabel.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold];
    self.gpuStatusLabel.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [root addSubview:self.gpuStatusLabel];

    // 2. Executable picker row
    NSTextField* exeLbl = [NSTextField labelWithString:@"Target .exe:"];
    exeLbl.frame = NSMakeRect(20, 496, 86, 20);
    exeLbl.autoresizingMask = NSViewMinYMargin;
    [root addSubview:exeLbl];

    self.exePathField = [[NSTextField alloc] initWithFrame:NSMakeRect(110, 494, 595, 24)];
    self.exePathField.stringValue = [self.projectRoot stringByAppendingPathComponent:@"build/win64/win64_gdk_triangle.exe"];
    self.exePathField.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    [root addSubview:self.exePathField];

    NSButton* browseBtn = [NSButton buttonWithTitle:@"Browse..." target:self action:@selector(onBrowseExe:)];
    browseBtn.frame = NSMakeRect(713, 490, 90, 32);
    browseBtn.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
    [root addSubview:browseBtn];

    // 3. Arguments & runner row
    NSTextField* argsLbl = [NSTextField labelWithString:@"Arguments:"];
    argsLbl.frame = NSMakeRect(20, 460, 86, 20);
    argsLbl.autoresizingMask = NSViewMinYMargin;
    [root addSubview:argsLbl];

    self.argsField = [[NSTextField alloc] initWithFrame:NSMakeRect(110, 458, 280, 24)];
    self.argsField.placeholderString = @"Optional (e.g. -nobattleye)";
    self.argsField.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.argsField];

    NSTextField* runLbl = [NSTextField labelWithString:@"Runner:"];
    runLbl.frame = NSMakeRect(405, 460, 55, 20);
    runLbl.autoresizingMask = NSViewMinYMargin;
    [root addSubview:runLbl];

    self.runnerPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(462, 456, 175, 26) pullsDown:NO];
    [self.runnerPopup addItemsWithTitles:@[@"WineForge (Wine 12)", @"CrossOver (XboxMetal)"]];
    self.runnerPopup.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.runnerPopup];

    NSTextField* budLbl = [NSTextField labelWithString:@"Budget (MiB):"];
    budLbl.frame = NSMakeRect(646, 460, 85, 20);
    budLbl.autoresizingMask = NSViewMinYMargin;
    [root addSubview:budLbl];

    self.budgetField = [[NSTextField alloc] initWithFrame:NSMakeRect(733, 458, 67, 24)];
    self.budgetField.stringValue = @"12124";
    self.budgetField.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.budgetField];

    // 4. Options & action buttons
    self.headlessCheck = [NSButton checkboxWithTitle:@"Headless (offscreen test)" target:nil action:nil];
    self.headlessCheck.frame = NSMakeRect(20, 422, 185, 22);
    self.headlessCheck.state = NSControlStateValueOff;
    self.headlessCheck.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.headlessCheck];

    self.inspectBtn = [NSButton buttonWithTitle:@"Inspect PE32+" target:self action:@selector(onInspect:)];
    self.inspectBtn.frame = NSMakeRect(220, 417, 130, 32);
    self.inspectBtn.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.inspectBtn];

    self.testBtn = [NSButton buttonWithTitle:@"Run Metal Test" target:self action:@selector(onRunNativeTest:)];
    self.testBtn.frame = NSMakeRect(356, 417, 135, 32);
    self.testBtn.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.testBtn];

    self.launchBtn = [NSButton buttonWithTitle:@"Launch with Metal" target:self action:@selector(onLaunch:)];
    self.launchBtn.bezelColor = [NSColor systemBlueColor];
    self.launchBtn.frame = NSMakeRect(498, 417, 160, 32);
    self.launchBtn.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.launchBtn];

    self.stopBtn = [NSButton buttonWithTitle:@"Stop" target:self action:@selector(onStop:)];
    self.stopBtn.frame = NSMakeRect(664, 417, 80, 32);
    self.stopBtn.enabled = NO;
    self.stopBtn.autoresizingMask = NSViewMinYMargin;
    [root addSubview:self.stopBtn];

    NSButton* clearBtn = [NSButton buttonWithTitle:@"Clear" target:self action:@selector(onClearLog:)];
    clearBtn.frame = NSMakeRect(748, 417, 55, 32);
    clearBtn.autoresizingMask = NSViewMinYMargin;
    [root addSubview:clearBtn];

    // 5. Log output console
    NSScrollView* scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 20, 780, 385)];
    scroll.hasVerticalScroller = YES;
    scroll.borderType = NSBezelBorder;
    scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;

    self.logView = [[NSTextView alloc] initWithFrame:scroll.bounds];
    self.logView.editable = NO;
    self.logView.backgroundColor = [NSColor colorWithRed:0.09 green:0.10 blue:0.12 alpha:1.0];
    self.logView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    scroll.documentView = self.logView;
    [root addSubview:scroll];

    [self refreshGpuInfo];
    [self appendLog:[NSString stringWithFormat:@"Xbox-to-Metal Layer ready (root: %@)\n", self.projectRoot]];

    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)onBrowseExe:(id)sender {
    (void)sender;
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.title = @"Select Windows or Xbox GDK .exe";
    if ([panel runModal] == NSModalResponseOK && panel.URL) {
        self.exePathField.stringValue = panel.URL.path;
    }
}

- (void)onClearLog:(id)sender {
    (void)sender;
    self.logView.string = @"";
}

- (void)runOneShotExecutable:(NSString*)exe
                   arguments:(NSArray<NSString*>*)args
                         env:(NSDictionary<NSString*, NSString*>*)extraEnv
                  workingDir:(NSString*)cwd
                   isLaunch:(BOOL)isLaunch {
    [self setBusy:YES];

    NSTask* task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:exe];
    task.arguments = args ?: @[];
    if (cwd.length > 0) {
        task.currentDirectoryURL = [NSURL fileURLWithPath:cwd];
    }
    if (extraEnv) {
        NSMutableDictionary* env = [NSMutableDictionary dictionaryWithDictionary:[[NSProcessInfo processInfo] environment]];
        [env addEntriesFromDictionary:extraEnv];
        task.environment = env;
    }

    NSPipe* pipe = [NSPipe pipe];
    task.standardOutput = pipe;
    task.standardError = pipe;

    NSFileHandle* fh = pipe.fileHandleForReading;
    __weak typeof(self) weakSelf = self;
    fh.readabilityHandler = ^(NSFileHandle* handle) {
        NSData* data = [handle availableData];
        if (data.length > 0) {
            NSString* str = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
            if (str) [weakSelf appendLog:str];
        }
    };

    task.terminationHandler = ^(NSTask* finished) {
        fh.readabilityHandler = nil;
        [weakSelf appendLog:[NSString stringWithFormat:@"\n[Process exited with code %d]\n",
                                                       finished.terminationStatus]];
        if (isLaunch) {
            [weakSelf stopHostDaemon];
        }
        weakSelf.activeGameTask = nil;
        [weakSelf setBusy:NO];
    };

    NSError* err = nil;
    if (![task launchAndReturnError:&err]) {
        [self appendLog:[NSString stringWithFormat:@"[Error launching %@: %@]\n", exe, err.localizedDescription]];
        if (isLaunch) [self stopHostDaemon];
        [self setBusy:NO];
        return;
    }
    self.activeGameTask = task;
}

- (void)stopHostDaemon {
    if (self.activeHostTask && self.activeHostTask.running) {
        [self.activeHostTask terminate];
    }
    self.activeHostTask = nil;
}

- (void)onInspect:(id)sender {
    (void)sender;
    NSString* exe = self.exePathField.stringValue;
    NSString* script = [self.projectRoot stringByAppendingPathComponent:@"tools/pe_inspector.py"];
    [self appendLog:[NSString stringWithFormat:@"\n=== Inspecting %@ ===\n", exe]];
    [self runOneShotExecutable:@"/usr/bin/python3" arguments:@[script, exe] env:nil workingDir:self.projectRoot isLaunch:NO];
}

- (void)onRunNativeTest:(id)sender {
    (void)sender;
    NSString* testBin = [self.projectRoot stringByAppendingPathComponent:@"build/test_native_metal"];
    [self appendLog:@"\n=== Running Native Metal Test Suite ===\n"];
    [self runOneShotExecutable:testBin arguments:@[] env:nil workingDir:self.projectRoot isLaunch:NO];
}

- (void)onLaunch:(id)sender {
    (void)sender;
    NSString* exePath = self.exePathField.stringValue;
    if (![[NSFileManager defaultManager] fileExistsAtPath:exePath]) {
        [self appendLog:[NSString stringWithFormat:@"[Error] File not found: %@\n", exePath]];
        return;
    }

    [self appendLog:[NSString stringWithFormat:@"\n=== Launching %@ ===\n", exePath]];

    BOOL headless = (self.headlessCheck.state == NSControlStateValueOn);
    NSMutableDictionary* extraEnv = [NSMutableDictionary dictionary];
    extraEnv[@"XMTL_HEADLESS"] = headless ? @"1" : @"0";
    NSString* budget = [self.budgetField.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
    if (budget.length > 0) {
        extraEnv[@"XMTL_VRAM_BUDGET_MB"] = budget;
    }
    if (self.runnerPopup.indexOfSelectedItem == 1) {
        extraEnv[@"XMTL_BOTTLE"] = @"XboxMetal";
    }

    NSMutableArray* args = [NSMutableArray arrayWithObject:exePath];
    NSString* rawArgs = [self.argsField.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
    if (rawArgs.length > 0) {
        for (NSString* part in [rawArgs componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceCharacterSet]]) {
            if (part.length > 0) [args addObject:part];
        }
    }

    NSString* runnerScript = [self.projectRoot stringByAppendingPathComponent:@"run_xbox_metal.sh"];
    [self runOneShotExecutable:@"/bin/zsh"
                     arguments:[@[runnerScript] arrayByAddingObjectsFromArray:args]
                           env:extraEnv
                    workingDir:self.projectRoot
                      isLaunch:YES];
}

- (void)onStop:(id)sender {
    (void)sender;
    if (self.activeGameTask && self.activeGameTask.running) {
        [self.activeGameTask terminate];
    }
    [self stopHostDaemon];
    [self appendLog:@"\n[Stopped by user]\n"];
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    [self onStop:nil];
    [NSApp terminate:nil];
}

@end

int main(int argc, const char* argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        XmtlLauncherDelegate* del = [[XmtlLauncherDelegate alloc] init];
        [NSApp setDelegate:del];
        [NSApp run];
    }
    return 0;
}
