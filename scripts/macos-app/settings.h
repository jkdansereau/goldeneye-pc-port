#import <Cocoa/Cocoa.h>

NSMutableDictionary<NSString *, NSString *> *iniValues(NSString *text);
NSString *iniApplying(NSString *text, NSDictionary<NSString *, NSString *> *changes);
BOOL editGameSettings(NSMutableDictionary<NSString *, NSString *> *values);
