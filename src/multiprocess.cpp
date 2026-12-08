#include "multiprocess.h"
#include "utility.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QLocalSocket>
#include <log.h>
#include <report.h>

static const char s_Key[]  = "mo-43d1a3ad-eeb0-4818-97c9-eda5216c29b5";
static const int s_Timeout = 5000;

using MOBase::reportError;

QString MOMultiProcess::installationId()
{
  static const QString id = [] {
    const QString dir = QDir::toNativeSeparators(
                            QDir::cleanPath(QCoreApplication::applicationDirPath()))
                            .toLower();
    return QString::fromLatin1(
        QCryptographicHash::hash(dir.toUtf8(), QCryptographicHash::Sha1)
            .toHex()
            .left(16));
  }();
  return id;
}

static QString primaryKey()
{
  return QString::fromLatin1(s_Key) + "-" + MOMultiProcess::installationId();
}

MOMultiProcess::MOMultiProcess(bool allowMultiple, QObject* parent)
    : QObject(parent), m_Ephemeral(false), m_OwnsSM(false)
{
  m_SharedMem.setKey(primaryKey());

  if (!m_SharedMem.create(1)) {
    if (m_SharedMem.error() == QSharedMemory::AlreadyExists) {
      if (!allowMultiple) {
        m_SharedMem.attach();
        m_Ephemeral = true;
      }
    }

    if ((m_SharedMem.error() != QSharedMemory::NoError) &&
        (m_SharedMem.error() != QSharedMemory::AlreadyExists)) {
      throw MOBase::MyException(tr("SHM error: %1").arg(m_SharedMem.errorString()));
    }
  } else {
    m_OwnsSM = true;
  }

  if (m_OwnsSM) {
    auto* server = new MOMultiProcessServer(primaryKey());
    server->moveToThread(&m_ServerThread);
    connect(&m_ServerThread, &QThread::finished, server, &QObject::deleteLater);
    connect(server, &MOMultiProcessServer::messageReceived, this,
            &MOMultiProcess::messageSent, Qt::QueuedConnection);

    m_ServerThread.setObjectName("multiprocess server");
    m_ServerThread.start();

    // listening when the constructor returns, as before
    QMetaObject::invokeMethod(server, &MOMultiProcessServer::listen,
                              Qt::BlockingQueuedConnection);
  }
}

MOMultiProcess::~MOMultiProcess()
{
  m_ServerThread.quit();
  m_ServerThread.wait();
}

void MOMultiProcess::sendMessage(const QString& message)
{
  if (m_OwnsSM) {
    // nobody there to receive the message
    return;
  }
  QLocalSocket socket(this);

  bool connected = false;
  for (int i = 0; i < 2 && !connected; ++i) {
    if (i > 0) {
      Sleep(250);
    }

    // other process may be just starting up
    socket.connectToServer(primaryKey(), QIODevice::WriteOnly);
    connected = socket.waitForConnected(s_Timeout);
  }

  if (!connected) {
    reportError(
        tr("failed to connect to running process: %1").arg(socket.errorString()));
    return;
  }

  socket.write(message.toUtf8());
  if (!socket.waitForBytesWritten(s_Timeout)) {
    if (socket.bytesToWrite()) {
      reportError(tr("failed to communicate with running process: %1")
                      .arg(socket.errorString()));
    }
  }

  socket.disconnectFromServer();
  socket.waitForDisconnected();
}

MOMultiProcessServer::MOMultiProcessServer(const QString& key)
    : m_Key(key), m_Server(nullptr)
{}

void MOMultiProcessServer::listen()
{
  m_Server = new QLocalServer(this);
  connect(m_Server, &QLocalServer::newConnection, this,
          &MOMultiProcessServer::receiveMessage);

  // has to be called before listen
  m_Server->setSocketOptions(QLocalServer::WorldAccessOption);
  if (!m_Server->listen(m_Key)) {
    MOBase::log::error("failed to listen for other processes: {}",
                       m_Server->errorString());
  }
}

void MOMultiProcessServer::receiveMessage()
{
  QLocalSocket* socket = m_Server->nextPendingConnection();
  if (!socket) {
    return;
  }

  connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);

  if (!socket->waitForReadyRead(s_Timeout)) {
    // check if there are bytes available; if so, it probably means the data was
    // already received by the time waitForReadyRead() was called and the
    // connection has been closed
    const auto av = socket->bytesAvailable();

    if (av <= 0) {
      const QString error = socket->errorString();
      MOBase::log::error("failed to receive data from secondary process: {}", error);

      // this is not the UI thread
      QMetaObject::invokeMethod(qApp, [error] {
        reportError(
            QObject::tr("failed to receive data from secondary process: %1").arg(error));
      });

      socket->disconnectFromServer();
      return;
    }
  }

  QString message = QString::fromUtf8(socket->readAll().constData());
  emit messageReceived(message);
  socket->disconnectFromServer();
}
