#import <Cocoa/Cocoa.h>
#import "settings.h"
#include <errno.h>
#include <unistd.h>

@interface DifficultyMenu : NSPopUpButton
- (void)missionChanged:(NSPopUpButton *)mission;
@end
@implementation DifficultyMenu
- (void)missionChanged:(NSPopUpButton *)mission { self.enabled = mission.selectedItem.representedObject != nil; }
@end

@interface TextureMenu : NSPopUpButton
@property NSInteger preferredIndex;
- (void)presetChanged:(NSPopUpButton *)preset;
@end
@implementation TextureMenu
- (void)presetChanged:(NSPopUpButton *)preset
{
    if (self.enabled) self.preferredIndex = self.indexOfSelectedItem;
    self.enabled = preset.indexOfSelectedItem != 1;
    [self selectItemAtIndex:self.enabled ? self.preferredIndex : 1];
}
@end

static NSPopUpButton *popup(NSArray<NSString *> *titles)
{
    NSPopUpButton *button = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [button addItemsWithTitles:titles];
    return button;
}

static NSString *gameOutput(NSString *engine, NSString *option)
{
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:engine];
    task.arguments = @[option];
    NSPipe *pipe = [NSPipe pipe];
    task.standardOutput = pipe;
    if (![task launchAndReturnError:nil]) return nil;
    NSData *data = [pipe.fileHandleForReading readDataToEndOfFile];
    [task waitUntilExit];
    if (task.terminationStatus != 0) return nil;
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

static void message(NSString *title, NSString *detail)
{
    NSAlert *alert = [[NSAlert alloc] init];
    alert.messageText = title;
    alert.informativeText = detail;
    [alert runModal];
}

static NSArray<NSString *> *launchOptions(NSString *engine, BOOL bundledXbla)
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp activateIgnoringOtherApps:YES];
    NSString *help = gameOutput(engine, @"--help");
    NSString *template = gameOutput(engine, @"--print-config-defaults");
    NSString *path = @"data/ge007.ini";
    NSError *readError = nil;
    NSString *disk = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&readError];
    if (!template.length || (!disk && readError.code != NSFileReadNoSuchFileError)) {
        message(@"Could not load game settings", readError.localizedDescription ?: @"Check the bundled engine.");
        return nil;
    }
    NSMutableDictionary *values = iniValues(template);
    [values addEntriesFromDictionary:iniValues(disk ?: @"")];
    NSDictionary *original = [values copy];
    if (!disk) {
        values[@"video.texturepack"] = @"gehd";
        if (bundledXbla) values[@"mod.xblahd"] = values[@"mod.xblachars"] = @"1";
    }
    NSPopUpButton *mission = popup(@[@"Main menu", @"Agent selection (skip opening)"]);
    for (NSString *line in [help componentsSeparatedByString:@"\n"]) {
        NSArray *words = [line componentsSeparatedByCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        NSString *arg = words.lastObject;
        if (![arg hasPrefix:@"-level_"] || arg.length != 9) continue;
        NSString *name = [[line substringToIndex:line.length - arg.length]
                          stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if (!name.length || [arg rangeOfCharacterFromSet:NSCharacterSet.decimalDigitCharacterSet.invertedSet
                                                options:0 range:NSMakeRange(7, 2)].location != NSNotFound) continue;
        [mission addItemWithTitle:name];
        mission.lastItem.representedObject = arg;
    }
    DifficultyMenu *difficulty = [[DifficultyMenu alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [difficulty addItemsWithTitles:@[@"Agent", @"Secret Agent", @"00 Agent", @"007"]];
    NSPopUpButton *preset = popup(@[@"Keep game settings", @"Original N64", @"PC port"]);
    TextureMenu *textures = [[TextureMenu alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [textures addItemsWithTitles:@[@"Bundled HD textures", @"Original textures"]];
    NSComboBox *mod = [[NSComboBox alloc] initWithFrame:NSZeroRect];
    mod.placeholderString = @"Use the in-game mod selection";
    for (NSString *name in [[NSFileManager.defaultManager contentsOfDirectoryAtPath:@"data/mods" error:nil]
                            sortedArrayUsingSelector:@selector(localizedStandardCompare:)]) {
        BOOL directory = NO;
        if (![name hasPrefix:@"."] && [NSFileManager.defaultManager fileExistsAtPath:
            [@"data/mods" stringByAppendingPathComponent:name] isDirectory:&directory] && directory)
            [mod addItemWithObjectValue:name];
    }
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 300, 58)];
    scroll.borderType = NSBezelBorder;
    scroll.hasVerticalScroller = YES;
    NSTextView *extra = [[NSTextView alloc] initWithFrame:scroll.contentView.bounds];
    extra.richText = NO;
    extra.automaticQuoteSubstitutionEnabled = NO;
    extra.automaticDashSubstitutionEnabled = NO;
    extra.autoresizingMask = NSViewWidthSizable;
    scroll.documentView = extra;
    [scroll.heightAnchor constraintEqualToConstant:58].active = YES;
    [scroll.widthAnchor constraintGreaterThanOrEqualToConstant:280].active = YES;
    NSButton *fresh = [NSButton checkboxWithTitle:@"Erase save and settings this time" target:nil action:nil];
    if ([mission itemWithTitle:values[@"launcher.mission"]]) [mission selectItemWithTitle:values[@"launcher.mission"]];
    if ([difficulty itemWithTitle:values[@"launcher.difficulty"]]) [difficulty selectItemWithTitle:values[@"launcher.difficulty"]];
    void (^readSettings)(void) = ^{
        if (!mission.selectedItem.representedObject) [mission selectItemAtIndex:[values[@"game.skipintro"] intValue] != 0];
        NSString *pack = values[@"video.texturepack"];
        if (textures.numberOfItems > 2) [textures removeItemAtIndex:2];
        if (pack.length && ![pack isEqual:@"gehd"]) [textures addItemWithTitle:[@"Custom: " stringByAppendingString:pack]];
        textures.enabled = YES;
        [textures selectItemAtIndex:!pack.length ? 1 : [pack isEqual:@"gehd"] ? 0 : 2];
        [textures presetChanged:preset];
        mod.stringValue = values[@"game.mod"] ?: @"";
    };
    void (^collectSettings)(void) = ^{
        if (!mission.selectedItem.representedObject) values[@"game.skipintro"] = mission.indexOfSelectedItem ? @"1" : @"0";
        if (textures.indexOfSelectedItem < 2) values[@"video.texturepack"] = textures.indexOfSelectedItem ? @"" : @"gehd";
        values[@"game.mod"] = mod.stringValue;
    };
    readSettings();
    mission.target = difficulty;
    mission.action = @selector(missionChanged:);
    [difficulty missionChanged:mission];
    preset.target = textures;
    preset.action = @selector(presetChanged:);
    NSData *encoded = [values[@"launcher.arguments"] dataUsingEncoding:NSUTF8StringEncoding];
    id savedArgs = encoded.length ? [NSJSONSerialization JSONObjectWithData:encoded options:0 error:nil] : nil;
    if ([savedArgs isKindOfClass:NSArray.class] && [savedArgs filteredArrayUsingPredicate:
         [NSPredicate predicateWithFormat:@"NOT (SELF isKindOfClass: %@)", NSString.class]].count == 0)
        extra.string = [savedArgs componentsJoinedByString:@"\n"];
    NSView *blank = NSGridCell.emptyContentView;
    NSGridView *grid = [NSGridView gridViewWithViews:@[
        @[[NSTextField labelWithString:@"Start at"], mission],
        @[[NSTextField labelWithString:@"Difficulty"], difficulty],
        @[[NSTextField labelWithString:@"Apply preset on play"], preset],
        @[[NSTextField labelWithString:@"Textures"], textures],
        @[[NSTextField labelWithString:@"Mod"], mod],
        @[[NSTextField labelWithString:@"Other arguments"], scroll],
        @[blank, [NSTextField labelWithString:@"Optional. One argument per line; no quotes needed."]],
        @[blank, fresh]]];
    grid.frame = (NSRect){NSZeroPoint, grid.fittingSize};
    NSAlert *panel = [[NSAlert alloc] init];
    panel.messageText = @"GoldenEye 007";
    panel.informativeText = @"Play with the current settings or choose a mission.";
    panel.accessoryView = grid;
    [panel addButtonWithTitle:@"Play"];
    [panel addButtonWithTitle:@"Cancel"];
    [panel addButtonWithTitle:@"All settings..."];
    [panel addButtonWithTitle:@"Game help"];
    for (;;) {
        NSModalResponse response = [panel runModal];
        if (response == NSAlertThirdButtonReturn) {
            [panel.window makeFirstResponder:nil];
            collectSettings();
            if (editGameSettings(values)) {
                // A preset reapplied at boot would silently undo the user's edits.
                [preset selectItemAtIndex:0];
                readSettings();
            }
            continue;
        }
        if (response == NSAlertThirdButtonReturn + 1) {
            NSAlert *info = [[NSAlert alloc] init];
            info.messageText = @"Game options and version";
            info.informativeText = [[help componentsSeparatedByString:@"solo levels"] firstObject] ?: @"Game help unavailable.";
            [info runModal];
            continue;
        }
        if (response != NSAlertFirstButtonReturn) return nil;
        NSMutableArray *args = [NSMutableArray array];
        if (mission.selectedItem.representedObject) {
            [args addObject:mission.selectedItem.representedObject];
            [args addObject:[NSString stringWithFormat:@"-hard%ld", (long)difficulty.indexOfSelectedItem]];
        }
        if (preset.indexOfSelectedItem) [args addObject:preset.indexOfSelectedItem == 1 ? @"-n64preset" : @"-portpreset"];
        NSMutableArray *lines = [NSMutableArray array];
        BOOL reset = fresh.state == NSControlStateValueOn;
        for (NSString *line in [extra.string componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
            if ([line isEqualToString:@"-fresh"] || [line isEqualToString:@"--fresh"]) reset = YES;
            else if (line.length) [lines addObject:line];
        }
        [args addObjectsFromArray:lines];
        if (reset) {
            NSAlert *confirm = [[NSAlert alloc] init];
            confirm.messageText = @"Erase saved progress and game settings?";
            confirm.informativeText = @"This removes the save and configuration for this ROM region. It cannot be undone.";
            [confirm addButtonWithTitle:@"Go back"];
            [confirm addButtonWithTitle:@"Erase and play"];
            if ([confirm runModal] != NSAlertSecondButtonReturn) continue;
            [args addObject:@"-fresh"];
        }
        if (reset) return args;
        [panel.window makeFirstResponder:nil];
        collectSettings();
        values[@"launcher.mission"] = mission.selectedItem.representedObject ? mission.titleOfSelectedItem : @"";
        values[@"launcher.difficulty"] = difficulty.titleOfSelectedItem;
        NSData *json = [NSJSONSerialization dataWithJSONObject:lines options:0 error:nil];
        if (json.length >= 480) {
            message(@"Additional arguments are too long", @"Shorten the arguments so they fit on a single INI line.");
            continue;
        }
        values[@"launcher.arguments"] = lines.count ? [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding] : @"";
        NSMutableDictionary *changes = [NSMutableDictionary dictionary];
        for (NSString *key in values) if (![original[key] isEqual:values[key]]) changes[key] = values[key];
        BOOL invalid = NO;
        for (NSString *key in changes) {
            NSString *v = changes[key];
            if ([v rangeOfCharacterFromSet:NSCharacterSet.newlineCharacterSet].location != NSNotFound ||
                [key lengthOfBytesUsingEncoding:NSUTF8StringEncoding] + [v lengthOfBytesUsingEncoding:NSUTF8StringEncoding] + 4 >= 512) {
                message(@"Value does not fit on one INI line", key);
                invalid = YES;
                break;
            }
        }
        if (invalid) continue;
        if (changes.count || !disk) {
            NSError *err = nil;
            NSString *now = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&err];
            if (!(disk ? [disk isEqual:now] : !now && err.code == NSFileReadNoSuchFileError)) {
                message(@"Game settings changed on disk", @"Reopen the launcher to read the latest settings. Nothing was overwritten.");
                return nil;
            }
            if (![iniApplying(disk ?: template, changes) writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:&err]) {
                message(@"Could not save game settings", err.localizedDescription);
                continue;
            }
        }
        return args;
    }
}

// Keep user files outside the signed app. Refresh asset links if it has moved.
static BOOL linkAsset(NSFileManager *fm, NSString *source, NSString *dest, NSError **error)
{
    NSString *old = [fm destinationOfSymbolicLinkAtPath:dest error:nil];
    if ([old isEqualToString:source]) return YES;
    if (old && ![fm removeItemAtPath:dest error:error]) return NO;
    if ([fm fileExistsAtPath:dest]) return YES;
    return [fm createSymbolicLinkAtPath:dest withDestinationPath:source error:error];
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        NSBundle *bundle = NSBundle.mainBundle;
        NSFileManager *fm = NSFileManager.defaultManager;
        NSString *region = [bundle objectForInfoDictionaryKey:@"GameRegion"];
        NSString *engine = [bundle pathForAuxiliaryExecutable:@"ge007"];
        NSString *assets = bundle.resourcePath;
        NSString *support = [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory,
                                     NSUserDomainMask, YES) firstObject];
        NSString *work = [[support stringByAppendingPathComponent:@"GoldenEye 007"]
                                   stringByAppendingPathComponent:region];
        NSError *error = nil;
        if ([fm createDirectoryAtPath:[work stringByAppendingPathComponent:@"mods"]
          withIntermediateDirectories:YES attributes:nil error:&error] &&
            [fm createDirectoryAtPath:[work stringByAppendingPathComponent:@"data"]
          withIntermediateDirectories:YES attributes:nil error:&error] &&
            [fm changeCurrentDirectoryPath:work]) {
            NSArray *files = @[[NSString stringWithFormat:@"data/ge007.%@.z64", region],
                               [@"data/pcmodels-" stringByAppendingString:region],
                               [@"data/pccg-" stringByAppendingString:region], @"mods/gehd"];
            for (NSString *file in files) {
                if (!linkAsset(fm, [assets stringByAppendingPathComponent:file], file, &error)) break;
            }
            NSString *xbla = [assets stringByAppendingPathComponent:@"xbla"];
            NSString *link = @"added-content/personal-app";
            BOOL bundledXbla = [fm fileExistsAtPath:[xbla stringByAppendingPathComponent:@"files/new"]] &&
                               [fm fileExistsAtPath:[xbla stringByAppendingPathComponent:@"files/original"]];
            if (!error && bundledXbla && [fm createDirectoryAtPath:@"added-content"
                    withIntermediateDirectories:YES attributes:nil error:&error])
                linkAsset(fm, xbla, link, &error);
            else if (!error && !bundledXbla && [[fm destinationOfSymbolicLinkAtPath:link error:nil]
                        hasSuffix:@".app/Contents/Resources/xbla"])
                [fm removeItemAtPath:link error:&error];
            BOOL interactive = argc == 1 || (argc == 2 && strncmp(argv[1], "-psn_", 5) == 0);
            if (!interactive && !error && ![fm fileExistsAtPath:@"data/ge007.ini"])
                [(bundledXbla ? @"[Video]\nTexturePack = gehd\n[Mod]\nXblaHd = 1\nXblaChars = 1\n" :
                                @"[Video]\nTexturePack = gehd\n") writeToFile:@"data/ge007.ini"
                    atomically:YES encoding:NSUTF8StringEncoding error:&error];
            if (!error && engine) {
                if (interactive) {
                    NSArray *options = launchOptions(engine, bundledXbla);
                    if (!options) return 0;
                    char *items[options.count + 2];
                    items[0] = (char *)engine.fileSystemRepresentation;
                    for (NSUInteger i = 0; i < options.count; i++) items[i + 1] = strdup([options[i] UTF8String]);
                    items[options.count + 1] = NULL;
                    execv(items[0], items);
                } else {
                    argv[0] = (char *)engine.fileSystemRepresentation;
                    execv(argv[0], argv);
                }
                error = [NSError errorWithDomain:NSPOSIXErrorDomain code:errno userInfo:nil];
            }
        }
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"Could not start GoldenEye 007";
        alert.informativeText = error.localizedDescription ?: @"Check the app and its Application Support folder.";
        [alert runModal];
        return 1;
    }
}
