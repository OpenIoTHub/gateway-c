include $(TOPDIR)/rules.mk

PKG_VERSION:=0.1.0
PKG_RELEASE:=1
PKG_PO_VERSION:=$(PKG_VERSION)-r$(PKG_RELEASE)

LUCI_TITLE:=LuCI support for the OpenIoTHub gateway (gateway-c)
LUCI_DESCRIPTION:=Status page with the QR code to add the gateway in the OpenIoTHub app, access log and settings.
LUCI_DEPENDS:=+luci-base +gateway-c +uclient-fetch

PKG_MAINTAINER:=Yu Fang <newfarry@126.com>

# Inside the luci feed this is ../../luci.mk; as a separate feed, luci.mk
# comes from the installed luci feed.
include $(if $(wildcard ../../luci.mk),../../luci.mk,$(TOPDIR)/feeds/luci/luci.mk)

# call BuildPackage - OpenWrt buildroot signature
