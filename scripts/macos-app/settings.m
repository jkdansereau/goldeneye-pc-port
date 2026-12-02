#import "settings.h"

static NSString *trim(NSString *s)
{
    return [s stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
}

// Use the last occurrence, just like configLoad. Keep the original text for untouched keys.
static NSMutableDictionary *scan(NSArray *lines, NSMutableDictionary *positions)
{
    NSMutableDictionary *values = [NSMutableDictionary dictionary];
    NSString *section = @"";
    for (NSUInteger i = 0; i < lines.count; i++) {
        NSString *s = trim(lines[i]);
        if ([s hasPrefix:@"["]) {
            NSRange end = [s rangeOfString:@"]"];
            if (end.location != NSNotFound) section = trim([s substringWithRange:NSMakeRange(1, end.location-1)]);
            continue;
        }
        if ([s hasPrefix:@"#"] || [s hasPrefix:@";"]) continue;
        NSRange eq = [s rangeOfString:@"="];
        if (eq.location == NSNotFound) continue;
        NSString *key = trim([s substringToIndex:eq.location]);
        if (!key.length) continue;
        if (section.length && ![key containsString:@"."]) key = [NSString stringWithFormat:@"%@.%@", section, key];
        key = key.lowercaseString;
        values[key] = trim([s substringFromIndex:NSMaxRange(eq)]);
        positions[key] = @(i);
    }
    return values;
}

NSMutableDictionary *iniValues(NSString *text)
{
    return scan([text componentsSeparatedByString:@"\n"], nil);
}

NSString *iniApplying(NSString *text, NSDictionary *changes)
{
    NSMutableArray *lines = [[text componentsSeparatedByString:@"\n"] mutableCopy];
    NSMutableDictionary *positions = [NSMutableDictionary dictionary];
    scan(lines, positions);
    for (NSString *key in [changes.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
        NSNumber *index = positions[key];
        if (!index) {
            // A fully qualified key is valid even after the last section header.
            [lines addObject:[NSString stringWithFormat:@"%@ = %@", key, changes[key]]];
        } else {
            NSString *line = lines[index.unsignedIntegerValue];
            NSString *prefix = [line substringToIndex:NSMaxRange([line rangeOfString:@"="])];
            lines[index.unsignedIntegerValue] = [NSString stringWithFormat:@"%@ %@%@", prefix, changes[key],
                                                 [line hasSuffix:@"\r"] ? @"\r" : @""];
        }
    }
    return [lines componentsJoinedByString:@"\n"];
}

@interface SettingsList : NSObject <NSTableViewDataSource, NSSearchFieldDelegate>
@property (strong) NSMutableDictionary *values;
@property (strong) NSArray *keys;
@property (strong) NSTableView *table;
@end
@implementation SettingsList
- (void)filter:(NSString *)query
{
    NSPredicate *p = [NSPredicate predicateWithBlock:^BOOL(NSString *key, NSDictionary *unused) {
        return ![key hasPrefix:@"launcher."] && (!query.length || [key localizedCaseInsensitiveContainsString:query]);
    }];
    self.keys = [[self.values.allKeys filteredArrayUsingPredicate:p] sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
    [self.table reloadData];
}
- (void)controlTextDidChange:(NSNotification *)n { [self filter:[n.object stringValue]]; }
- (NSInteger)numberOfRowsInTableView:(NSTableView *)t { return self.keys.count; }
- (id)tableView:(NSTableView *)t objectValueForTableColumn:(NSTableColumn *)col row:(NSInteger)row
{
    NSString *key = self.keys[row];
    return [col.identifier isEqual:@"key"] ? key : self.values[key];
}
- (void)tableView:(NSTableView *)t setObjectValue:(id)value forTableColumn:(NSTableColumn *)col row:(NSInteger)row
{
    self.values[self.keys[row]] = trim(value);
}
@end

BOOL editGameSettings(NSMutableDictionary *values)
{
    SettingsList *list = [[SettingsList alloc] init];
    list.values = [values mutableCopy];
    list.table = [[NSTableView alloc] init];
    for (NSString *name in @[@"key", @"value"]) {
        NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:name];
        col.editable = [name isEqual:@"value"];
        col.title = col.editable ? @"Value (double-click to edit)" : @"Section.Option";
        col.width = col.editable ? 300 : 220;
        [list.table addTableColumn:col];
    }
    list.table.usesAlternatingRowBackgroundColors = YES;
    list.table.dataSource = list;
    [list filter:@""];
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 0, 550, 265)];
    scroll.hasVerticalScroller = YES;
    scroll.documentView = list.table;
    NSSearchField *search = [[NSSearchField alloc] initWithFrame:NSMakeRect(0, 275, 550, 24)];
    search.placeholderString = @"Find a setting, e.g. xbla, mouse or audio";
    search.delegate = list;
    NSView *view = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 550, 300)];
    [view addSubview:scroll]; [view addSubview:search];
    NSAlert *panel = [[NSAlert alloc] init];
    panel.messageText = @"Game settings";
    panel.informativeText = @"For Xbox 360 characters, enable mod.xblahd and mod.xblachars. Leave mod.xbladump blank for bundled assets, or enter an external dump folder.";
    panel.accessoryView = view;
    [panel addButtonWithTitle:@"Apply"]; [panel addButtonWithTitle:@"Cancel"];
    panel.window.initialFirstResponder = search;
    if ([panel runModal] != NSAlertFirstButtonReturn) return NO;
    [panel.window makeFirstResponder:nil];
    [values setDictionary:list.values];
    return YES;
}
