#include <kernel/poll.h>
#include <kernel/netdev.h>
#include <kernel/kernel.h>
#include <errno.h>
#include <string.h>
#include <kernel/file.h>
#include <sys/fcntl.h>

static netdev_t* devices[NETDEV_MAX_DEVICES];
static size_t device_count;

uint64_t netdev_lock(netdev_t* dev) {
  uint64_t flags = interrupts_save_disable();
  spinlock_lock(&dev->lock);
  return flags;
}

void netdev_unlock(netdev_t* dev, uint64_t flags) {
  spinlock_unlock(&dev->lock);
  interrupts_restore(flags);
}

bool netdev_valid_mac(const uint8_t mac[6]) {
  if(mac == NULL || (mac[0] & 1)) {
    return false;
  }
  uint8_t any = 0;
  for(unsigned i = 0; i < 6; i++) {
    any |= mac[i];
  }
  return any != 0;
}

static int64_t netdev_file_read(file_t* file, void* buffer, size_t capacity) {
  if(capacity == 0) { return 0; }
  size_t length;
  int result = netdev_receive(file->private_data, buffer, capacity, &length);
  return result ? result : (int64_t)length;
}

static int64_t netdev_file_write(file_t* file, const void* buffer, size_t length) {
  if(length == 0) { return 0; }
  int result = netdev_transmit(file->private_data, buffer, length);
  return result ? result : (int64_t)length;
}

static int netdev_file_stat(file_t* file, struct stat* out) {
  netdev_t* dev = file->private_data;
  memset(out, 0, sizeof(*out));
  out->st_mode = S_IFCHR | 0666;
  out->st_nlink = 1;
  out->st_rdev = dev->device.dev;
  out->st_blksize = NETDEV_FRAME_MAX;
  return 0;
}

static short netdev_file_poll(file_t* file) {
  netdev_t* dev = file->private_data;
  uint64_t flags = netdev_lock(dev);
  short result = dev->running && dev->link_up ? 0 : POLLERR;
  if((file->mode & FILE_MODE_READ) && dev->rx_count) { result |= POLLIN; }
  if((file->mode & FILE_MODE_WRITE) && dev->running && dev->link_up && dev->ops->tx_poll) { result |= dev->ops->tx_poll(dev); }
  netdev_unlock(dev, flags);
  return result;
}

static int netdev_file_close(file_t* file) {
  netdev_t* dev = file->private_data;
  uint64_t flags = netdev_lock(dev);
  poll_device_remove(&dev->raw_files, file);
  netdev_unlock(dev, flags);
  return 0;
}

static const file_ops_t netdev_file_ops = {
  .poll = netdev_file_poll, .close = netdev_file_close,
  .packet_max = NETDEV_FRAME_MAX,
  .read = netdev_file_read, .write = netdev_file_write, .stat = netdev_file_stat,
};

static int netdev_device_open(char_device_t* device, int flags, file_t** out) {
  unsigned mode;
  switch(flags & O_ACCMODE) {
    case O_RDONLY: mode = FILE_MODE_READ; break;
    case O_WRONLY: mode = FILE_MODE_WRITE; break;
    case O_RDWR: mode = FILE_MODE_READ | FILE_MODE_WRITE; break;
    default: return -EINVAL;
  }
  *out = file_create(&netdev_file_ops, device->driver_data, mode);
  if(!*out) { return -ENOMEM; }
  netdev_t* dev = device->driver_data;
  uint64_t saved = netdev_lock(dev);
  poll_device_add(&dev->raw_files, *out);
  netdev_unlock(dev, saved);
  return 0;
}

int netdev_register(netdev_t* dev) {
  if(dev == NULL || dev->ops == NULL || dev->ops->transmit == NULL || !netdev_valid_mac(dev->mac)) {
    return -EINVAL;
  }
  for(size_t i = 0; i < device_count; i++) {
    if(devices[i] == dev) {
      return -EEXIST;
    }
  }
  if(device_count == NETDEV_MAX_DEVICES) {
    return -ENOSPC;
  }
  memcpy(dev->name, "eth0", 5);
  dev->name[3] += (char)device_count;
  dev->device = (char_device_t){.name = dev->name, .access_mode = FILE_MODE_READ | FILE_MODE_WRITE,
    .open = netdev_device_open, .driver_data = dev, .minor_count = 1};
  int result = char_device_register(&dev->device);
  if(result != 0) {
    return result;
  }
  devices[device_count++] = dev;
  return 0;
}

size_t netdev_count(void) {
  return device_count;
}

netdev_t* netdev_get(size_t index) {
  return index < device_count ? devices[index] : NULL;
}

int netdev_transmit(netdev_t* dev, const void* frame, size_t length) {
  if(dev == NULL || frame == NULL || dev->ops == NULL || dev->ops->transmit == NULL) {
    return -EINVAL;
  }
  if(length < 14 || length > NETDEV_FRAME_MAX) {
    return -EMSGSIZE;
  }
  uint64_t flags = netdev_lock(dev);
  int result = !dev->running || !dev->link_up ? -ENETDOWN : dev->ops->transmit(dev, frame, length);
  netdev_unlock(dev, flags);
  return result;
}

void netdev_rx_enqueue_locked(netdev_t* dev, const void* frame, size_t length) {
  if(length < 14 || length > NETDEV_FRAME_MAX) {
    dev->stats.rx_errors++;
    return;
  }
  dev->stats.rx_packets++;
  dev->stats.rx_bytes += length;
  // Protocol delivery is independent of raw readers, including raw queue pressure.
  if(dev->protocol_enabled && ((frame && ((const uint8_t*)frame)[12] == 8) &&
     (((const uint8_t*)frame)[13] == 0 || ((const uint8_t*)frame)[13] == 6))) {
    if(dev->protocol_count == NETDEV_RX_QUEUE_SIZE) {
      dev->protocol_dropped++;
    } else {
      unsigned tail = (dev->protocol_head + dev->protocol_count) % NETDEV_RX_QUEUE_SIZE;
      memcpy(dev->protocol_queue[tail].data, frame, length);
      dev->protocol_queue[tail].length = length;
      dev->protocol_count++;
    }
  }
  if(dev->rx_count == NETDEV_RX_QUEUE_SIZE) {
    dev->stats.rx_dropped++;
    return;
  }
  unsigned tail = (dev->rx_head + dev->rx_count) % NETDEV_RX_QUEUE_SIZE;
  memcpy(dev->rx_queue[tail].data, frame, length);
  dev->rx_queue[tail].length = length;
  if(++dev->rx_count == 1) { poll_device_notify(dev->raw_files, POLLIN); }
}

int netdev_receive(netdev_t* dev, void* frame, size_t capacity, size_t* length) {
  if(dev == NULL || frame == NULL || length == NULL) {
    return -EINVAL;
  }
  *length = 0;
  uint64_t flags = netdev_lock(dev);
  int result = -EAGAIN;
  if(dev->rx_count != 0) {
    *length = dev->rx_queue[dev->rx_head].length;
    if(capacity < *length) {
      result = -EMSGSIZE;
    } else {
      memcpy(frame, dev->rx_queue[dev->rx_head].data, *length);
      dev->rx_head = (dev->rx_head + 1) % NETDEV_RX_QUEUE_SIZE;
      dev->rx_count--;
      result = 0;
    }
  }
  netdev_unlock(dev, flags);
  return result;
}

int netdev_protocol_receive(netdev_t* dev, void* frame, size_t* length) {
  uint64_t flags = netdev_lock(dev);
  if(!dev->protocol_count) {
    netdev_unlock(dev, flags);
    return -EAGAIN;
  }
  *length = dev->protocol_queue[dev->protocol_head].length;
  memcpy(frame, dev->protocol_queue[dev->protocol_head].data, *length);
  dev->protocol_head = (dev->protocol_head + 1) % NETDEV_RX_QUEUE_SIZE;
  dev->protocol_count--;
  netdev_unlock(dev, flags);
  return 0;
}

int netdev_set_mac(netdev_t* dev, const uint8_t mac[6]) {
  if(dev == NULL || dev->ops == NULL || !netdev_valid_mac(mac)) {
    return -EINVAL;
  }
  uint64_t flags = netdev_lock(dev);
  int result = dev->ops->set_mac ? dev->ops->set_mac(dev, mac) : -EOPNOTSUPP;
  if(result == 0) {
    memcpy(dev->mac, mac, 6);
  }
  netdev_unlock(dev, flags);
  return result;
}

int netdev_reset(netdev_t* dev) {
  if(dev == NULL || dev->ops == NULL) {
    return -EINVAL;
  }
  uint64_t flags = netdev_lock(dev);
  int result = dev->ops->reset ? dev->ops->reset(dev) : -EOPNOTSUPP;
  poll_device_notify(dev->raw_files, dev->running && dev->link_up ? POLLOUT : POLLERR);
  netdev_unlock(dev, flags);
  return result;
}

void netdev_get_stats(netdev_t* dev, netdev_stats_t* stats) {
  if(dev == NULL || stats == NULL) {
    return;
  }
  uint64_t flags = netdev_lock(dev);
  *stats = dev->stats;
  netdev_unlock(dev, flags);
}
