#ifndef MODORGANIZER_NEXUSAUTHORS_INCLUDED
#define MODORGANIZER_NEXUSAUTHORS_INCLUDED

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QTimer>
#include <deque>
#include <vector>

class OrganizerCore;
class QNetworkReply;

// Asks Nexus for the author and uploader of the mods installed from it, for the author
// column of the mod list. The public GraphQL API takes up to 80 mods per query and needs
// no API key, so the user's key and its daily quota are not used: about 45 queries for a
// list of 3,600 mods, one at a time. What Nexus answers is kept in each mod's meta.ini
// (author, uploader, uploaderId, authorsChecked), so a mod is asked for once, and again
// only when Nexus gave nothing and a month has passed. Lists shipped with their meta.ini
// files need no query at all.
class NexusAuthors : public QObject
{
  Q_OBJECT

public:
  explicit NexusAuthors(OrganizerCore& core);

  // asks for the mods installed from Nexus that have no answer yet
  void queryMissing();

  // asks for these mods (indexes of ModInfo), again when forced
  void query(const std::vector<unsigned int>& modIndexes, bool force);

private:
  struct Pending
  {
    QString modName;
    QString domain;
    int modId;
  };

  OrganizerCore& m_Core;
  QNetworkAccessManager m_Network;
  std::deque<Pending> m_Queue;
  std::vector<Pending> m_InFlight;
  QTimer m_Changed;  // coalesces the refreshes of the mod list

  void sendNext();
  void onReply(QNetworkReply* reply);
  bool isWanted(unsigned int modIndex, bool force, Pending& pending) const;
};

#endif  // MODORGANIZER_NEXUSAUTHORS_INCLUDED
