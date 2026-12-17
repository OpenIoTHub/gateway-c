include $(TOPDIR)/rules.mk

PKG_NAME:=gateway-c
PKG_VERSION:=0.1.0
PKG_RELEASE:=1

# gateway-c is synced to the public OpenIoTHub/gateway-c repository.
PKG_SOURCE_PROTO:=git
PKG_SOURCE_URL:=https://github.com/OpenIoTHub/gateway-c.git
PKG_SOURCE_VERSION:=a8b08765a0c301f4e236cdac654bc93b2e9145e9
PKG_SOURCE_SUBMODULES:=skip
PKG_MIRROR_HASH:=skip

PKG_MAINTAINER:=Yu Fang <newfarry@126.com>
# PKG_LICENSE / PKG_LICENSE_FILES: fill in once the source repository carries a LICENSE file.

PKG_BUILD_PARALLEL:=1
PKG_CONFIG_DEPENDS:=CONFIG_GATEWAY_C_SSH

include $(INCLUDE_DIR)/package.mk
include $(INCLUDE_DIR)/cmake.mk

define Package/gateway-c
  SECTION:=net
  CATEGORY:=Network
  SUBMENU:=Web Servers/Proxies
  TITLE:=OpenIoTHub gateway (C implementation)
  URL:=https://github.com/OpenIoTHub/gateway-c
  DEPENDS:=+libopenssl +ca-bundle +GATEWAY_C_SSH:libssh2 +libatomic
endef

define Package/gateway-c/description
  gateway-c is the OpenIoTHub gateway written in C. It lets the OpenIoTHub
  app reach TCP/UDP/serial/SSH/WebSocket targets in the local network from
  anywhere. It is wire and config compatible with gateway-go, at a fraction
  of the size. Install luci-app-gateway-c for a web interface with the QR
  code used to add this gateway in the app.
endef

define Package/gateway-c/config
	config GATEWAY_C_SSH
		bool "SSH forwarding (ConnectSSH, pulls in libssh2)"
		depends on PACKAGE_gateway-c
		default y
endef

CMAKE_OPTIONS += \
	-DOIH_BUILD_TESTS=OFF \
	-DOIH_WITH_TLS=ON \
	-DOIH_WITH_SSH=$(if $(CONFIG_GATEWAY_C_SSH),ON,OFF) \
	-DOIH_BUILD_VERSION=$(PKG_VERSION) \
	-DOIH_BUILD_COMMIT=$(PKG_SOURCE_VERSION) \
	-DOIH_BUILD_BY=openwrt

define Package/gateway-c/conffiles
/etc/config/gateway-c
/etc/gateway-c/gateway-c.yaml
endef

define Package/gateway-c/install
	$(INSTALL_DIR) $(1)/usr/bin
	$(INSTALL_BIN) $(PKG_INSTALL_DIR)/usr/bin/gateway-c $(1)/usr/bin/
	$(INSTALL_DIR) $(1)/etc/init.d
	$(INSTALL_BIN) ./files/gateway-c.init $(1)/etc/init.d/gateway-c
	$(INSTALL_DIR) $(1)/etc/config
	$(INSTALL_CONF) ./files/gateway-c.config $(1)/etc/config/gateway-c
	$(INSTALL_DIR) $(1)/lib/upgrade/keep.d
	$(INSTALL_DATA) ./files/gateway-c.upgrade $(1)/lib/upgrade/keep.d/gateway-c
endef

$(eval $(call BuildPackage,gateway-c))
