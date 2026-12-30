---
title: Financial Support
nav_order: 0
---

This project burns a lot of human hours and AI tokens. The larger that it gets, 
the more that commitment will increase with it.

To help supplement the ongoing costs of building and maintaining this project,
ezp2p may come up with some monetization plans as detailed in this document.

## Levee Hosting

Levee was created with being hosted in mind; that is to say, decisions were made
from the start that are pro-hoster as well as pro-user.

Hosting a Levee primarily costs bandwidth, but it would be easy for ezp2p to 
deploy this to a Kubernetes cluster and charge a nominal fee for users to 
access.

The Levee is blind and doesn't store data long-term, so this is an easy win for 
users while also supporting ezp2ps efforts. 

## Nimbus Hosting

Nimbus is a little tricker however it's a blind master, so ezp2p could safely 
host this without being able to see peoples data.

Ezp2p could also provide long-term backups to S3 on behalf of the user, and 
restoration services as required. All of this is easily templatable, but Nimbus 
being new, we'd need to code some functionality into it.

Regardless, this would also be another revenue stream for ezp2p if we decide to 
monetize.
