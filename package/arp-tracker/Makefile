include $(TOPDIR)/rules.mk

PKG_NAME:=arp-tracker
PKG_VERSION:=1.0.0
PKG_RELEASE:=1

ARP_TRACKER_DIR:=$(CURDIR)
PKG_BUILD_DIR:=$(BUILD_DIR)/$(PKG_NAME)

include $(INCLUDE_DIR)/package.mk

define Package/arp-tracker
  SECTION:=utils
  CATEGORY:=Utilities
  TITLE:=ARP-based Home Assistant device tracker
  DEPENDS:=+libmosquitto-nossl
endef

define Package/arp-tracker/description
Monitors Linux neighbour events and publishes device presence to Home Assistant
over MQTT.
endef

define Package/arp-tracker/conffiles
/etc/config/arp_tracker
endef

define Build/Prepare
	$(INSTALL_DIR) $(PKG_BUILD_DIR)
	$(CP) $(ARP_TRACKER_DIR)/src/arp_tracker.c $(PKG_BUILD_DIR)/
endef

define Build/Compile
	$(TARGET_CC) $(TARGET_CPPFLAGS) $(TARGET_CFLAGS) \
		-Wall -Wextra -pthread \
		-o $(PKG_BUILD_DIR)/arp_tracker \
		$(PKG_BUILD_DIR)/arp_tracker.c \
		$(TARGET_LDFLAGS) -lmosquitto
endef

define Package/arp-tracker/install
	$(INSTALL_DIR) $(1)/usr/bin $(1)/etc/init.d $(1)/etc/config
	$(INSTALL_BIN) $(PKG_BUILD_DIR)/arp_tracker $(1)/usr/bin/arp_tracker
	$(INSTALL_BIN) $(ARP_TRACKER_DIR)/files/arp_tracker.init \
		$(1)/etc/init.d/arp_tracker
	$(INSTALL_CONF) $(ARP_TRACKER_DIR)/files/arp_tracker.config \
		$(1)/etc/config/arp_tracker
endef

$(eval $(call BuildPackage,arp-tracker))
