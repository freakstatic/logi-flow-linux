bool settingsDomain();
bool discoveryDomain();
bool deviceDomain();
bool identityDomain();
bool legacyContextHeaders();

int main() {
    return settingsDomain() && discoveryDomain() && deviceDomain() && identityDomain() && legacyContextHeaders() ? 0
                                                                                                                 : 1;
}
