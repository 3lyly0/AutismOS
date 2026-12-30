#ifndef AUTISMOS_ATA_H
#define AUTISMOS_ATA_H

/*
 * AutismOS legacy ATA PIO block driver (Step 3.6).
 *
 * Probes both legacy IDE channels (primary 0x1F0/0x3F6 and secondary
 * 0x170/0x376), master and slave, using bounded polling and IDENTIFY DEVICE.
 * Present disks are registered read-only in the block-device registry as
 * "ata0m", "ata0s", "ata1m", and "ata1s".  ATAPI devices are ignored here.
 * Absence of any ATA disk is normal and never fatal.
 */

/* Probe and register ATA disks; returns the number registered (0 if none). */
int ata_probe(void);

#endif /* AUTISMOS_ATA_H */
