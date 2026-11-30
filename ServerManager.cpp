#include "ServerManager.hpp"

ServerManager::ServerManager() {}

ServerManager::ServerManager(const std::vector<ServerConfig>& servers)
	: _servers(servers) {}	

ServerManager::ServerManager(const ServerManager& other) {
	*this = other;
}

ServerManager& ServerManager::operator=(const ServerManager& other) {
	if (this != &other) {
		_servers = other._servers;
		_pollFds = other._pollFds;
		_clients = other._clients;
		_listenSockets = other._listenSockets;
		_cgiPipes = other._cgiPipes;
	}
	return *this;
}

ServerManager::~ServerManager() {
	while (!_clients.empty()) {
		removeClient(_clients.begin()->first);
	}
	for (std::map<int, size_t>::iterator it = _listenSockets.begin(); it != _listenSockets.end(); ++it) {
		close(it->first);
	}
}

static std::string ipv4ToString(const struct sockaddr_in& clientAddr) {
	uint32_t ip = ntohl(clientAddr.sin_addr.s_addr);
	std::ostringstream oss;
	oss << ((ip >> 24) & 0xFF) << "."
		<< ((ip >> 16) & 0xFF) << "."
		<< ((ip >> 8) & 0xFF) << "."
		<< (ip & 0xFF);
	return oss.str();
}

int ServerManager::acceptConnection(int listenFd, std::string& clientIp) {
	struct sockaddr_in clientAddr;
	std::memset(&clientAddr, 0, sizeof(clientAddr));
	socklen_t addrLen = sizeof(clientAddr);

	// extracts the first connection request and creates new fd for the client
	int clientFd = accept(listenFd, reinterpret_cast<struct sockaddr*>(&clientAddr), &addrLen);
	// if there are no pending connections, return to the polling loop
	if (clientFd < 0) {
		std::cerr << "Error: accept() failed for listenFd " << listenFd << "\n";
		return -1; // safely exit the function to keep the server loop running
	}
	clientIp = ipv4ToString(clientAddr);
	return clientFd;
}

void ServerManager::setClientNonBlocking(int clientFd) {
	fcntl(clientFd, F_SETFL, O_NONBLOCK);
}

void ServerManager::registerClientSocket(int clientFd, std::vector<struct pollfd>& pendingFds) {
	struct pollfd pfd;
	pfd.fd = clientFd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	pendingFds.push_back(pfd);
}

void ServerManager::configureClient(Client& client, int listenFd, const std::string& clientIp) {
	std::map<int, size_t>::iterator it = _listenSockets.find(listenFd);
	if (it != _listenSockets.end()) {
		client.setServer(_servers[it->second]);
	}

	client.setVirtualHosts(_servers);
	client.setClientIp(clientIp);
}

void ServerManager::acceptClient(int listenFd, std::vector<struct pollfd>& pendingFds) {
	std::string clientIp;
	int clientFd = acceptConnection(listenFd, clientIp);
	if (clientFd < 0) {
		return;
	}

	setClientNonBlocking(clientFd);
	registerClientSocket(clientFd, pendingFds);

	Client client(clientFd);
	configureClient(client, listenFd, clientIp);
	_clients[clientFd] = client;
}

void ServerManager::registerCgiPipe(int pipeFd, int clientFd, std::vector<struct pollfd>& pendingFds) {
	if (pipeFd < 0) {
		return;
	}
	struct pollfd pfd;
	pfd.fd = pipeFd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	pendingFds.push_back(pfd);
	_cgiPipes[pipeFd] = clientFd;
}

void ServerManager::unregisterCgiPipe(int pipeFd) {
	if (pipeFd < 0) {
		return;
	}
	_cgiPipes.erase(pipeFd);
	for (std::vector<struct pollfd>::iterator it = _pollFds.begin();
		it != _pollFds.end(); ++it) {
		if (it->fd == pipeFd) {
			_pollFds.erase(it);
			break;
		}
	}
}

void ServerManager::unregisterClientCgiPipes(int clientFd) {
	for (std::map<int, int>::iterator it = _cgiPipes.begin(); it != _cgiPipes.end(); ) {
		if (it->second == clientFd) {
			int pipeFd = it->first;
			_cgiPipes.erase(it++);
			for (std::vector<struct pollfd>::iterator pIt = _pollFds.begin(); pIt != _pollFds.end(); ++pIt) {
				if (pIt->fd == pipeFd) {
					_pollFds.erase(pIt);
					break;
				}
			}
		} else {
			++it;
		}
	}
}

void ServerManager::syncClientPollEventsByFd(int clientFd, const Client& client) {
	for (size_t i = 0; i < _pollFds.size(); ++i) {
		if (_pollFds[i].fd == clientFd) {
			updateClientPollEvents(i, client);
			break;
		}
	}
}

void ServerManager::removeClient(int clientFd) {
	unregisterClientCgiPipes(clientFd);
	std::map<int, Client>::iterator cIt = _clients.find(clientFd);
	if (cIt != _clients.end()) {
		cIt->second.cleanupCgi();
		_clients.erase(cIt);
	}
	close(clientFd);
	for (std::vector<struct pollfd>::iterator it = _pollFds.begin(); it != _pollFds.end(); ++it) {
		if (it->fd == clientFd) {
			_pollFds.erase(it);
			break;
		}
	}
}

bool ServerManager::removeCompletedClient(int clientFd, Client& client) {
	if (client.getClientState() != Client::DONE) {
		return false;
	}

	client.handleDone();
	removeClient(clientFd);
	return true;
}

bool ServerManager::handleClientInput(size_t pollIndex, int clientFd, Client& client) {
	// handle POLLHUP only if there's no data left to read
	if ((_pollFds[pollIndex].revents & POLLHUP) &&
		!(_pollFds[pollIndex].revents & POLLIN)) {
		removeClient(clientFd);
		return true;
	}

	// read incoming data if readable
	if (_pollFds[pollIndex].revents & POLLIN) {
		client.handleRead();
	}

	// if read caused client disconnect / error, clean up immediately
	return removeCompletedClient(clientFd, client);
}

void ServerManager::processClient(int clientFd, Client& client, std::vector<struct pollfd>& pendingFds) {
	if (client.getClientState() == Client::PROCESSING) {
		client.handleProcessing();
		if (client.getClientState() == Client::CGI_PIPE_WAIT) {
			registerCgiPipe(client.getCgiPipeFd(), clientFd, pendingFds);
		}
	}
}

void ServerManager::writeClientResponse(size_t pollIndex, Client& client) {
	// send response if socket is writable
	if ((_pollFds[pollIndex].revents & POLLOUT) && (client.getClientState() == Client::WRITING_RESPONSE)) {
		client.handleWrite();
	}
}

void ServerManager::updateClientPollEvents(size_t pollIndex, const Client& client) {
	// keep poll events synchronized with client state
	if (client.getClientState() == Client::WRITING_RESPONSE) {
		_pollFds[pollIndex].events = POLLOUT;
	} else {
		_pollFds[pollIndex].events = POLLIN;
	}
}

bool ServerManager::handleCgiPipeEvent(size_t pollIndex) {
	int pipeFd = _pollFds[pollIndex].fd;
	std::map<int, int>::iterator pipeIter = _cgiPipes.find(pipeFd);
	if (pipeIter == _cgiPipes.end()) {
		return false;
	}

	int clientFd = pipeIter->second;
	std::map<int, Client>::iterator clientIter = _clients.find(clientFd);
	if (clientIter == _clients.end()) {
		unregisterCgiPipe(pipeFd);
		return true;
	}

	Client& client = clientIter->second;
	if (_pollFds[pollIndex].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
		client.handleCgiPipeWait();
	}

	if (client.getClientState() != Client::CGI_PIPE_WAIT) {
		unregisterCgiPipe(pipeFd);
		syncClientPollEventsByFd(clientFd, client);
		return true;
	}
	return false;
}

void ServerManager::checkCgiTimeouts() {
	std::vector<int> timedOutPipes;
	for (std::map<int, int>::const_iterator it = _cgiPipes.begin(); it != _cgiPipes.end(); ++it) {
		std::map<int, Client>::iterator cIt = _clients.find(it->second);
		if (cIt != _clients.end() && cIt->second.hasCgiTimedOut()) {
			timedOutPipes.push_back(it->first);
		}
	}

	for (size_t i = 0; i < timedOutPipes.size(); ++i) {
		int pipeFd = timedOutPipes[i];
		std::map<int, int>::iterator pIt = _cgiPipes.find(pipeFd);
		if (pIt == _cgiPipes.end()) {
			continue;
		}
		int clientFd = pIt->second;
		unregisterCgiPipe(pipeFd);

		std::map<int, Client>::iterator cIt = _clients.find(clientFd);
		if (cIt != _clients.end()) {
			cIt->second.handleCgiTimeout();
			syncClientPollEventsByFd(clientFd, cIt->second);
		}
	}
}

void ServerManager::checkClientTimeouts() {
	for (std::map<int, Client>::iterator it = _clients.begin(); it != _clients.end(); ) {
		if (it->second.clientHasTimedOut()) {
			int clientFd = it->first;
			++it;
			removeClient(clientFd);
		} else {
			++it;
		}
	}
}

bool ServerManager::handleClientEvent(size_t pollIndex, std::vector<struct pollfd>& pendingFds) {
	int currentFd = _pollFds[pollIndex].fd;
	std::map<int, Client>::iterator clientIter = _clients.find(currentFd);
	if (clientIter == _clients.end()) {
		return false;
	}

	Client& client = clientIter->second;
	if (handleClientInput(pollIndex, currentFd, client)) {
		return true;
	}

	processClient(currentFd, client, pendingFds);
	writeClientResponse(pollIndex, client);
	if (removeCompletedClient(currentFd, client)) {
		return true;
	}

	updateClientPollEvents(pollIndex, client);
	return false;
}

void ServerManager::registerListeningSocket(int listenFd, size_t serverIndex, const std::string& host, int port, std::set<std::pair<std::string, int> >& boundAddresses) {
	// add the successfully bound host and port to our tracking set
	boundAddresses.insert(std::make_pair(host, port));

	// Map the new socket to its configuration so acceptClient() can pass it to the Client
	_listenSockets[listenFd] = serverIndex;

	// Register the listening socket in the dynamic poll vector
	struct pollfd pfd;
	pfd.fd = listenFd;
	pfd.events = POLLIN;
	pfd.revents = 0;
	_pollFds.push_back(pfd);
}

int ServerManager::createListeningSocket(const ServerConfig& server, struct addrinfo*& serverInfo) {
	struct addrinfo hints;
	std::memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET; // restricts the results to ipV4 addresses
	hints.ai_socktype = SOCK_STREAM; // requests a TCP stream socket
	hints.ai_flags = AI_PASSIVE; // indicates the socket will be used for bind()/listen() (a server socket)

	std::string host = server.getHost();
	std::string portStr = server.createPortString();
	// resolves the host & port string into a struct addrinfo (linked list)
	// serverInfo = result of hints + host and port
	if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &serverInfo) != 0) {
		std::cerr << "Error: getaddrinfo failed\n";
		return -1;
	}

	// socket() asks the kernel to create a new socket fd using the info from getaddrinfo()
	int listenFd = socket(serverInfo->ai_family, serverInfo->ai_socktype, serverInfo->ai_protocol);
	if (listenFd < 0) {
		freeaddrinfo(serverInfo);
		return -1;
	}
	return listenFd;
}

bool ServerManager::setListeningSocketNonBlocking(int listenFd) {
	if (fcntl(listenFd, F_SETFL, O_NONBLOCK) == -1) {
		std::cerr << "Failed to set non-blocking flag" << std::endl;
		close(listenFd);
		return false;
	}
	return true;
}

bool ServerManager::bindListeningSocket(int listenFd, struct addrinfo* serverInfo, const std::string& host, const std::string& portStr) {
	if (bind(listenFd, serverInfo->ai_addr, serverInfo->ai_addrlen) < 0) {
		std::cerr << "Error: bind failed for " << host << ":" << portStr << "\n";
		close(listenFd);
		freeaddrinfo(serverInfo);
		return false;
	}

	freeaddrinfo(serverInfo);
	return true;
}

void ServerManager::enableAddressReuse(int listenFd) {
	int opt = 1;
	setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
}

bool ServerManager::startListening(int listenFd) {
	// call listen() to mark a bound TCP socket as a passive socket
	// it will wait for incoming connection requests until the server accepts them
	if (listen(listenFd, 128) < 0) {
		std::cerr << "Error: listen failed\n";
		close(listenFd);
		return false;
	}
	return true;
}

bool ServerManager::configureListeningSocket(int listenFd, struct addrinfo* serverInfo, const std::string& host, const std::string& portStr) {
	// allow immediate reuse of the port
	enableAddressReuse(listenFd);

	if (!setListeningSocketNonBlocking(listenFd)) {
		freeaddrinfo(serverInfo);
		return false;
	}

	if (!bindListeningSocket(listenFd, serverInfo, host, portStr)) {
		return false;
	}

	if (!startListening(listenFd)) {
		return false;
	}
	return true;
}

void ServerManager::initServers() {
	std::set<std::pair<std::string, int> > boundAddresses;
	
	for (size_t i = 0; i < _servers.size(); ++i) {
		std::string host = _servers[i].getHost();
		int port = _servers[i].getPort();

		// check if this host:port combination is already bound
		// if yes, skip and rely on the HTTP Host header to route traffic later
		if (boundAddresses.count(std::make_pair(host, port)) > 0) {
			std::cout << "Virtual host detected for " << host << ":" << port
					  << " - skipping socket creation.\n";
			continue;
		}

		struct addrinfo* serverInfo;
		std::string portStr = _servers[i].createPortString();
		int listenFd = createListeningSocket(_servers[i], serverInfo);
		if (listenFd < 0) {
			throw std::runtime_error("Failed to create listening socket");
		}
		
		if (!configureListeningSocket(listenFd, serverInfo, host, portStr)) {
			throw std::runtime_error("Failed to configure listening socket");
		}

		registerListeningSocket(listenFd, i, host, port, boundAddresses);
	}
}

bool ServerManager::waitForEvents() {
	if (poll(&_pollFds[0], _pollFds.size(), POLL_TIMEOUT_MS) >= 0) {
		return true;
	}

	if (errno == EINTR) {
		return false;
	}

	std::cerr << "Error: poll() failed: " << std::strerror(errno) << std::endl;
	return false;
}

void ServerManager::addPendingClients(std::vector<struct pollfd>& pendingFds) {
	if (pendingFds.empty()) {
		return;
	}

	_pollFds.insert(_pollFds.end(), pendingFds.begin(), pendingFds.end());
	pendingFds.clear();
}

bool ServerManager::handlePollEvent(size_t pollIndex, std::vector<struct pollfd>& pendingFds) {
	int currentFd = _pollFds[pollIndex].fd;
	std::map<int, size_t>::iterator serverIter = _listenSockets.find(currentFd); // <listenFd, Server index>
	std::map<int, int>::iterator pipeIter = _cgiPipes.find(currentFd); // <pipeFd, clientFd>

	if (_pollFds[pollIndex].revents & (POLLERR | POLLNVAL)) {
		if (serverIter != _listenSockets.end()) {
			// it's a listening socket so we close listenFd and remove it from _listenSockets/_pollFds
			std::cerr << "Critical error on listening socket fd: " << currentFd << std::endl;
			close(currentFd);
			_listenSockets.erase(serverIter);
			_pollFds.erase(_pollFds.begin() + pollIndex);
		} else if (pipeIter != _cgiPipes.end()) {
			return handleCgiPipeEvent(pollIndex);
		} else {
			// it is definitely a client socket, safe to remove
			removeClient(currentFd);
		}
		return true;
	}

	// if the event is on a listening socket, accept the new client
	if (serverIter != _listenSockets.end()) {
		if (_pollFds[pollIndex].revents & POLLIN) {
			acceptClient(currentFd, pendingFds);
		}
		return false;
	}

	if (pipeIter != _cgiPipes.end()) {
		return handleCgiPipeEvent(pollIndex);
	}

	// handle existing client traffic
	return handleClientEvent(pollIndex, pendingFds);
}

void ServerManager::processPollEvents(std::vector<struct pollfd>& pendingFds) {
	for (size_t i = 0; i < _pollFds.size(); ) {
		// checks if any events were returned for the current socket
		if (_pollFds[i].revents == 0) {
			++i;
			continue;
		}

		if (handlePollEvent(i, pendingFds)) {
			continue;
		}
		++i;
	}
}

void ServerManager::run(volatile sig_atomic_t& g_running) {
	initServers();

	// initialize a temporary container to hold newly accepted client file descriptors during the current polling cycle
	std::vector<struct pollfd> pendingFds;

	// begins the infinite event loop that keeps the server running continuously
	while (g_running) {
		if (!waitForEvents()) {
			continue;
		}
		processPollEvents(pendingFds);
		checkCgiTimeouts();
		checkClientTimeouts();
		addPendingClients(pendingFds);
	}
}