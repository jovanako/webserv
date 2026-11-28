#include "ConfigParser.hpp"

ConfigParser::ConfigParser()
	: _configFilePath(normalizePath("webserv.conf", NULL)),
	  _configDir(extractDirectory(_configFilePath)),
	  _currentTokenIndex(0) {}

ConfigParser::ConfigParser(char **envp)
	: _configFilePath(normalizePath("webserv.conf", envp)),
	  _configDir(extractDirectory(_configFilePath)),
	  _currentTokenIndex(0) {}

ConfigParser::ConfigParser(std::string filePath, char **envp)
	: _configFilePath(normalizePath(filePath, envp)),
	  _configDir(extractDirectory(_configFilePath)),
	  _currentTokenIndex(0) {
		if (filePath.empty()) {
			throw std::runtime_error("Config Error: Configuration file path cannot be empty");
		}
}

ConfigParser::ConfigParser(const ConfigParser& other) {
	*this = other;
}

ConfigParser& ConfigParser::operator=(const ConfigParser& other) {
	if (this != &other) {
		_configFilePath = other._configFilePath;
		_configDir = other._configDir;
		_tokens = other._tokens;
		_currentTokenIndex = other._currentTokenIndex;
		_servers = other._servers;
	}
	return *this;
}

ConfigParser::~ConfigParser() {}

const std::string& ConfigParser::getConfigFilePath() const {
	return _configFilePath;
}

const std::string& ConfigParser::getConfigDir() const {
	return _configDir;
}

std::vector<ServerConfig> ConfigParser::parse() {
	tokenize();
	
	_currentTokenIndex = 0;

	while (_currentTokenIndex < _tokens.size()) {
		if (_tokens[_currentTokenIndex] == "server") {
			_currentTokenIndex++;
			parseServerBlock();
		} else {
			throw std::runtime_error("Config Error: 'server' token missing, found token: '" + _tokens[_currentTokenIndex] + "'");
		}
	}

	if (_servers.empty()) {
		throw std::runtime_error("Config Error: No server blocks in configuration file");
	}

	return _servers;
}

static std::string extractPwd(char **envp) {
	if (envp == NULL) {
		return "";
	}
	for (size_t i = 0; envp[i] != NULL; ++i) {
		std::string entry(envp[i]);
		if (entry.compare(0, 4, "PWD=") == 0) {
			return entry.substr(4);
		}
	}
	return "";
}

static void removeComment(std::string& line) {
	size_t commentPos = line.find('#');
	if (commentPos != std::string::npos) {
		line.erase(commentPos);
	}
}

static void isolatePunctuation(std::string& line) {
	for (size_t i = 0; i < line.length(); ++i) {
		if (line[i] == '{' || line[i] == '}' || line[i] == ';') {
			line.insert(i + 1, " ");
			line.insert(i, " ");
			i += 2;
		}
	}
}

static void parseListenTarget(const std::string& token, std::string& host, std::string& portStr) {
	host = "0.0.0.0";
	portStr = token;

	size_t colonPos = token.find(':');
	if (colonPos != std::string::npos) {
		host = token.substr(0, colonPos);
		portStr = token.substr(colonPos + 1);
	}
	// check if the token is just an IP address (contains dots but no colon)
	else if (token.find('.') != std::string::npos) {
		host = token;
		portStr = "80";
	}
}

static int parseListenPort(const std::string& portStr) {
	if (portStr.empty()) {
		throw std::runtime_error("Config Error: Missing port in listen directive");
	}
	for (size_t i = 0; i < portStr.length(); ++i) {
		if (!std::isdigit(static_cast<unsigned char>(portStr[i]))) {
			throw std::runtime_error("Config Error: Invalid port '" + portStr + "'");
		}
	}
	if (portStr.length() > 5) {
		throw std::runtime_error("Config Error: Port out of range '" + portStr + "'");
	}
	
	int port = std::atoi(portStr.c_str());
	if (port < 1 || port > 65535) {
		throw std::runtime_error("Config Error: Port out of range '" + portStr + "'");
	}
	return port;
}

static size_t parseSizeUnit(const std::string& sizeStr, std::string& numPart) {
	char lastChar = sizeStr[sizeStr.length() - 1];
	size_t multiplier = 1;
	numPart = sizeStr;

	if (lastChar == 'K' || lastChar == 'k') {
		multiplier = 1024;
		numPart = sizeStr.substr(0, sizeStr.length() - 1);
	} else if (lastChar == 'M' || lastChar == 'm') {
		multiplier = 1048576;
		numPart = sizeStr.substr(0, sizeStr.length() - 1);
	} else if (lastChar == 'G' || lastChar == 'g') {
		multiplier = 1073741824;
		numPart = sizeStr.substr(0, sizeStr.length() - 1);
	}
	return multiplier;
}

static size_t multiplySizeValue(size_t value, size_t multiplier, const std::string& originalSize) {
	// maximum possible value for a size_t variable
	size_t maxSize = (size_t)-1;

	// check for overflow before multiplying
	if (value > maxSize / multiplier) {
		throw std::runtime_error("Config Error: client_max_body_size value is too large and causes overflow: '" + originalSize + "'");
	}

	return value * multiplier;
}

static size_t parseSizeNumber(const std::string& numPart, const std::string& originalSize) {
	std::istringstream stream(numPart);
	size_t value;
	if (!(stream >> value) || !stream.eof()) {
		throw std::runtime_error("Config Error: Invalid client_max_body_size value '" + originalSize + "'");
	}
	return value;
}

void ConfigParser::tokenize() {
	struct stat st;
	if (stat(_configFilePath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
		throw std::runtime_error("File not found or invalid file: " + _configFilePath); // check message
	}
	std::ifstream configFile(_configFilePath.c_str());
	if (!configFile.is_open()) {
		throw std::runtime_error("Could not open config file: " + _configFilePath);
	}

	std::string line;
	while (std::getline(configFile, line)) {

		removeComment(line);

		isolatePunctuation(line);

		appendLineTokens(line);
	}
}

std::string ConfigParser::getNextToken() {
	if (_currentTokenIndex >= _tokens.size()) {
		throw std::runtime_error("Config Error: Unexpected end of file.");
	}
	return _tokens[_currentTokenIndex++];
}

std::string ConfigParser::resolveConfigPath(const std::string& path) const {
	if (path.empty()) {
		return path;
	}
	if (path[0] == '/') {
		return normalizePath(path, NULL);
	}
	return normalizePath(_configDir + "/" + path, NULL);
}

/*If path is relative and envp provides an absolute PWD, ConfigParser::normalizePath first 
prepends PWD to anchor it. It then splits the path on /, strips empty and . segments, resolves .. by 
popping prior segments (clamping at / for absolute paths or preserving leading .. for relative ones), a
nd joins the remaining segments back into a clean path (returning / or . if none remain).*/
std::string ConfigParser::normalizePath(const std::string& path, char **envp) const {
	std::string fullPath = path;
	if (fullPath.empty() || fullPath[0] != '/') {
		std::string pwd = extractPwd(envp);
		if (!pwd.empty() && pwd[0] == '/') {
			fullPath = pwd + "/" + fullPath;
		}
	}

	bool isAbsolute = (!fullPath.empty() && fullPath[0] == '/');
	std::istringstream stream(fullPath);
	std::string segment;
	std::vector<std::string> segments;

	while (std::getline(stream, segment, '/')) {
		if (segment.empty() || segment == ".") {
			continue;
		}
		if (segment == "..") {
			if (!segments.empty() && segments.back() != "..") {
				segments.pop_back();
			} else if (!isAbsolute) {
				segments.push_back(segment);
			}
		} else {
			segments.push_back(segment);
		}
	}

	if (segments.empty()) {
		if (isAbsolute) {
			return "/";
		}
		return ".";
	}

	std::string normalized;
	if (isAbsolute) {
		normalized = "/";
	} else {
		normalized = "";
	}
	for (size_t i = 0; i < segments.size(); ++i) {
		if (i > 0) {
			normalized += "/";
		}
		normalized += segments[i];
	}
	return normalized;
}

std::string ConfigParser::extractDirectory(const std::string& filePath) const {
	size_t lastSlash = filePath.find_last_of('/');
	if (lastSlash == std::string::npos) {
		return ".";
	}
	if (lastSlash == 0) {
		return "/";
	}
	return filePath.substr(0, lastSlash);
}

void ConfigParser::appendLineTokens(const std::string& line) {
	std::istringstream stream(line);
	std::string word;
	while (stream >> word) {
		_tokens.push_back(word);
	}
}

std::vector<std::string> ConfigParser::getTokensUntilSemicolon() {
	std::vector<std::string> tokens;
	std::string token = getNextToken();

	while (token != ";") {
		tokens.push_back(token);
		token = getNextToken();
	}
	return tokens;
}

std::string ConfigParser::getErrorPagePath(const std::vector<std::string>& args) const {
	// an error_page directive needs at least one code and one path (min 2 args)
	if (args.size() < 2) {
		throw std::runtime_error("Config Error: error_page requires at least one status code and a file path");
	}

	// the last argument immediately before the semicolon is always the path
	return resolveConfigPath(args[args.size() - 1]);
}

void ConfigParser::verifyToken(const std::string& expected) {
    if (_currentTokenIndex >= _tokens.size() || _tokens[_currentTokenIndex] != expected) {
        throw std::runtime_error("Config Error: Expected Token '" + expected + "' not found.");
    }
    _currentTokenIndex++;
}

size_t ConfigParser::parseSize(const std::string& sizeStr) {
	if (sizeStr.empty())
		return 0;

	std::string numPart;
	size_t multiplier = parseSizeUnit(sizeStr, numPart);
	size_t value = parseSizeNumber(numPart, sizeStr);
	return multiplySizeValue(value, multiplier, sizeStr);
}

void ConfigParser::parseServerBlock() {
	ServerConfig server;
	verifyToken("{");

	while (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] != "}") {
		parseServerDirective(server, getNextToken()); //whole master tree for possible directives
	}
	verifyToken("}");
	addDefaultLocation(server); // adding defaults if no location provided
	_servers.push_back(server);
}

//if location doesnt have a directive but serverdoes add that one, else set some defaults
void ConfigParser::addServerDefaultsToLocation(const ServerConfig& server, LocationConfig& location) const {
	if (location.getRoot().empty() && !server.getRoot().empty()) {
		location.setRoot(server.getRoot());
	}

	if (location.getIndex().empty()) {
		if (!server.getIndex().empty()) {
			location.setIndex(server.getIndex());
		} else {
			location.addIndex("index.html");
		}
	}

	if (location.getAllowedMethods().empty()) {
		if (!server.getAllowedMethods().empty()) {
			location.setAllowedMethods(server.getAllowedMethods());
		} else {
			location.addAllowedMethod("GET");
			location.addAllowedMethod("POST");
			location.addAllowedMethod("DELETE");
		}
	}

	if (!location.hasAutoindex()) {
		location.setAutoindex(server.getAutoIndex());
	}

	if (location.getUploadStore().empty() && !server.getUploadStore().empty()) {
		location.setUploadStore(server.getUploadStore());
	}

	if (!location.hasClientMaxBodySize()) {
		location.setClientMaxBodySize(server.getClientMaxBodySize());
	}

	if (location.getRedirect().first == 0 && server.getRedirect().first != 0) {
		location.setRedirect(server.getRedirect().first, server.getRedirect().second);
	}

	const std::map<std::string, std::string>& serverCgi = server.getCgiHandlers();
	for (std::map<std::string, std::string>::const_iterator it = serverCgi.begin(); it != serverCgi.end(); ++it) {
		if (location.getCgiHandlers().find(it->first) == location.getCgiHandlers().end()) {
			location.addCgiHandler(it->first, it->second);
		}
	}

	const std::map<int, std::string>& serverErrors = server.getErrorPages();
	for (std::map<int, std::string>::const_iterator it = serverErrors.begin(); it != serverErrors.end(); ++it) {
		if (location.getErrorPages().find(it->first) == location.getErrorPages().end()) {
			location.addErrorPage(it->first, it->second);
		}
	}
}

void ConfigParser::addDefaultLocation(ServerConfig& server) const {
	if (server.getLocations().empty()) {
		LocationConfig defaultLocation;
		defaultLocation.setPath("/");
		addServerDefaultsToLocation(server, defaultLocation);
		server.addLocation(defaultLocation);
	}
}

void ConfigParser::parseServerDirective(ServerConfig& server, const std::string& directive) {
	if (directive == "listen") {
		parseListenDirective(server);
	}
	else if (directive == "root") {
		parseRoot(server);
	}
	else if (directive == "index") {
		parseIndex(server);
	}
	else if (directive == "allow_methods") {
		parseAllowedMethods(server);
	}
	else if (directive == "return") {
		parseReturn(server);
	}
	else if (directive == "autoindex") {
		parseAutoindex(server);
	}
	else if (directive == "upload_store") {
		parseUploadStore(server);
	}
	else if (directive == "cgi_pass") {
		parseCgi(server);
	}
	else if (directive == "server_name") {
		parseServerNames(server);
	}
	else if (directive == "client_max_body_size") {
		parseMaxBodySize(server);
	}
	else if (directive == "error_page") {
		parseErrorPage(server);
	}
	else if (directive == "location") {
		parseLocationBlock(server);
	}
	else {
		throw std::runtime_error("Config Error: Unknown server directive '" + directive + "'\n");
	}
}

void ConfigParser::parseLocationBlock(ServerConfig &server) {
	LocationConfig location;
	std::string locPath = getNextToken();
	while (locPath.length() > 1 && locPath[locPath.length() - 1] == '/') {
		locPath.erase(locPath.length() - 1);
	}
	location.setPath(locPath);
	verifyToken("{");

	while (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] != "}") {
		parseLocationDirective(location, getNextToken()); //master tree but for location directives
	}
	verifyToken("}");
	addServerDefaultsToLocation(server, location);
	server.addLocation(location);
}

void ConfigParser::parseLocationDirective(LocationConfig& location, const std::string& directive) {
	if (directive == "root") {
		parseRoot(location);
	}
	else if (directive == "index") {
		parseIndex(location);
	}
	else if (directive == "allow_methods") {
		parseAllowedMethods(location);
	}
	else if (directive == "autoindex") {
		parseAutoindex(location);
	}
	else if (directive == "upload_store") {
		parseUploadStore(location);
	}
	else if (directive == "client_max_body_size") {
		parseMaxBodySize(location);
	}
	else if (directive == "cgi_pass"){
		parseCgi(location);
	}
	else if (directive == "return") {
		parseReturn(location);
	}
	else if (directive == "error_page" || directive == "error_pages") {
		parseErrorPage(location);
	}
	else {
		throw std::runtime_error("Config Error: Unknown location directive '" + directive + "'\n");
	}
}

void ConfigParser::parseListenDirective(ServerConfig& server) {
	std::string token = getNextToken();
	std::string host;
	std::string portStr;
	parseListenTarget(token, host, portStr);
	int port = parseListenPort(portStr); //confirming appropriate port

	server.setHost(host);
	server.setPort(port);
	verifyToken(";");
}

void ConfigParser::parseServerNames(ServerConfig& server) {
	if (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] == ";") {
		throw std::runtime_error("Config Error: 'server_name' directive requires at least one name argument");
	}
	while (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] != ";") {
		server.addServerName(getNextToken());
	}
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseMaxBodySize(T& config) {
	config.setClientMaxBodySize(parseSize(getNextToken()));
	verifyToken(";");
}

template <typename T>
void ConfigParser::addErrorPageCodes(T& config, const std::vector<std::string>& args, const std::string& errorPath) {
	// all preceding arguments are the status codes
	for (size_t i = 0; i < args.size() - 1; ++i) {
		for (size_t j = 0; j < args[i].length(); ++j) {
			if (!std::isdigit(static_cast<unsigned char>(args[i][j]))) {
				throw std::runtime_error("Config Error: Invalid error_page status code '" + args[i] + "'");
			}
		}
		config.addErrorPage(std::atoi(args[i].c_str()), errorPath);
	}
}

template <typename T>
void ConfigParser::parseErrorPage(T& config) {
	std::vector<std::string> args = getTokensUntilSemicolon();
	std::string errorPath = getErrorPagePath(args);
	addErrorPageCodes(config, args, errorPath);
}

template <typename T>
void ConfigParser::parseIndex(T& config) {
	// check if the very next token is the semicolon (meaning no arguments were given)
	if (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] == ";") {
		throw std::runtime_error("Config Error: 'index' directive requires at least one file argument");
	}

	while (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] != ";") {
		config.addIndex(getNextToken());
	}
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseAllowedMethods(T& config) {
	if (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] == ";") {
		throw std::runtime_error("Config Error: 'allow_methods' directive requires at least one method argument");
	}

	while (_currentTokenIndex < _tokens.size() && _tokens[_currentTokenIndex] != ";") {
		std::string method = getNextToken();

		if (method != "GET" && method != "POST" && method != "DELETE") {
			throw std::runtime_error("ConfigError: Invalid or unsupported method '" + method + "' in allow_methods directive");
		}
		config.addAllowedMethod(method);
	}
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseRoot(T& config) {
	config.setRoot(resolveConfigPath(getNextToken()));
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseAutoindex(T& config) {
	std::string autoindexValue = getNextToken();
	if (autoindexValue == "on") {
		config.setAutoindex(true);
	} else if (autoindexValue == "off") {
		config.setAutoindex(false);
	} else {
		throw std::runtime_error("Config Error: invalid autoindex");
	}
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseUploadStore(T& config) {
	config.setUploadStore(resolveConfigPath(getNextToken()));
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseCgi(T& config) {
	std::string extension = getNextToken();
	if (extension == ";") {
		throw std::runtime_error("Config Error: 'cgi_pass' requires an extension argument (e.g., .py)");
	}
	std::string path = getNextToken();
	if (path == ";") {
		throw std::runtime_error("Config Error: 'cgi_pass' requires an executable path argument");
	}
	config.addCgiHandler(extension, resolveConfigPath(path));
	verifyToken(";");
}

template <typename T>
void ConfigParser::parseReturn(T& config) {
	std::string codeStr = getNextToken();

	// ensure the redirect code contains only digits
	for (size_t i = 0; i < codeStr.length(); ++i) {
		if (!std::isdigit(static_cast<unsigned char>(codeStr[i]))) {
			throw std::runtime_error("Config Error: Invalid return status code '" + codeStr + "'");
		}
	}

	int code = std::atoi(codeStr.c_str());
	std::string url = getNextToken();
	config.setRedirect(code, url);
	verifyToken(";");
}