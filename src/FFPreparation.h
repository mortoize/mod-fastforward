#ifndef FF_PREPARATION_H
#define FF_PREPARATION_H

#include <string>

class ChatHandler;
class Player;

namespace FFPreparation
{
bool Preview(ChatHandler* handler, char const* args);
bool Apply(ChatHandler* handler, char const* args);
bool Reserve(ChatHandler* handler, char const* args);
bool Status(ChatHandler* handler, char const* args);
bool Cancel(ChatHandler* handler, char const* args);
bool List(ChatHandler* handler, char const* args);
bool History(ChatHandler* handler, char const* args);
bool Retry(ChatHandler* handler, char const* args);
bool Restore(ChatHandler* handler, char const* args);
bool ListSpecs(ChatHandler* handler, char const* args);
bool ListProfiles(ChatHandler* handler, char const* args);
void RegisterScripts();
}
#endif
